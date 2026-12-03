#pragma once

#include "JobProbe.h"
#include <windows.h>
#include <wincrypt.h>
#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <vector>

namespace aa::compatibility {
struct MapAddresses {uintptr_t draw, material, pack, packCall;};
using JobAddresses=aa::jobprobe::Addresses;

#ifndef AA_GAME_ATS
struct Fingerprint {
    const unsigned char* prefix;
    size_t prefixSize;
    size_t size;
    const uint16_t* relocations;
    size_t relocationCount;
    std::array<unsigned char,32> digest;
    const unsigned char* detourInstructions=nullptr;
    uint16_t detourOffset=0;
    uint16_t detourSize=0;
};

inline bool readImage(uintptr_t address,void* output,size_t size) {
    SIZE_T read=0;
    return address && size<=UINTPTR_MAX-address &&
        ReadProcessMemory(GetCurrentProcess(),reinterpret_cast<const void*>(address),output,size,&read) && read==size;
}

// TruckersMP inserts a mid-function callback and moves the displaced instructions
// into a trampoline. Reconstruct those bytes only in our fingerprint copy after
// checking the callback owner, saved instructions and exact return address.
inline bool restoreMapDetour(std::vector<unsigned char>& normalized,uintptr_t candidate,
                             const Fingerprint& rule,HMODULE owner) {
    if(!owner || !rule.detourInstructions || rule.detourSize!=23 ||
       size_t(rule.detourOffset)+rule.detourSize>normalized.size())return false;
    auto* patch=normalized.data()+rule.detourOffset;
    const unsigned char jumpStart[]={0x50,0x48,0xb8};
    const unsigned char jumpEnd[]={0x48,0x87,0x04,0x24,0xc3};
    if(std::memcmp(patch,jumpStart,sizeof jumpStart) || std::memcmp(patch+11,jumpEnd,sizeof jumpEnd) ||
       !std::all_of(patch+16,patch+23,[](unsigned char byte){return byte==0x90;}))return false;
    uintptr_t address=0;
    std::memcpy(&address,patch+3,8);
    std::array<unsigned char,0x81> bridge{};
    if(!readImage(address,bridge.data(),bridge.size()))return false;
    auto pointer=[&bridge](size_t offset){uintptr_t result=0;std::memcpy(&result,bridge.data()+offset,8);return result;};
    const auto original=candidate+rule.detourOffset;
    if(pointer(8)!=original || pointer(0x4b)!=original || pointer(0x3c)!=address+0x6a)return false;
    for(size_t offset:{size_t(0x1e),size_t(0x5c)}) {
        HMODULE callbackModule=nullptr;
        if(!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS|GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                              reinterpret_cast<LPCWSTR>(pointer(offset)),&callbackModule) || callbackModule!=owner)return false;
    }
    const unsigned char bridgeCode[]={
        0x48,0x8d,0x64,0x24,0xf8,0x50,0x48,0xb8,0,0,0,0,0,0,0,0,
        0x48,0x89,0x44,0x24,0x08,0x58,0x9c,0x48,0x83,0xec,0x20,0x50,0x48,0xb8,0,0,
        0,0,0,0,0,0,0x48,0x89,0x44,0x24,0x08,0x48,0xb8,0,0,0,
        0,0,0,0,0,0x48,0x89,0x44,0x24,0x10,0x48,0xb8,0,0,0,0,
        0,0,0,0,0x48,0x89,0x44,0x24,0x18,0x48,0xb8,0,0,0,0,0,
        0,0,0,0x48,0x89,0x44,0x24,0x20,0x58,0x50,0x48,0xb8,0,0,0,0,
        0,0,0,0,0x48,0x87,0x04,0x24,0xc3,0xcc,0x48,0x8d,0xa4,0x24,0xc8,0x01,
        0,0,0x48,0x89,0xf1,0x4c,0x89,0xf2,0x48,0x8d,0xa4,0x24,0x38,0xfe,0xff,0xff,0xc3
    };
    const auto trampoline=pointer(0x2d);
    for(size_t offset:{size_t(8),size_t(0x1e),size_t(0x2d),size_t(0x3c),size_t(0x4b),size_t(0x5c)})
        std::fill_n(bridge.data()+offset,8,0);
    if(bridge.size()!=sizeof bridgeCode || std::memcmp(bridge.data(),bridgeCode,bridge.size()))return false;
    std::array<unsigned char,39> displaced{};
    if(!readImage(trampoline,displaced.data(),displaced.size()) ||
       std::memcmp(displaced.data(),rule.detourInstructions,23) ||
       std::memcmp(displaced.data()+23,jumpStart,sizeof jumpStart) ||
       std::memcmp(displaced.data()+34,jumpEnd,sizeof jumpEnd))return false;
    uintptr_t continuation=0;
    std::memcpy(&continuation,displaced.data()+26,8);
    if(continuation!=original+23)return false;
    std::copy_n(rule.detourInstructions,23,patch);
    return true;
}

class CodeSection {
    uintptr_t start=0;
    std::vector<unsigned char> bytes;
    HMODULE detourOwner=nullptr;
public:
    explicit CodeSection(void* image,HMODULE owner=GetModuleHandleW(L"core_ets2mp.dll")):detourOwner(owner) {
        const auto base=reinterpret_cast<uintptr_t>(image);
        IMAGE_DOS_HEADER dos{};
        IMAGE_NT_HEADERS64 nt{};
        if(!readImage(base,&dos,sizeof dos) || dos.e_magic!=IMAGE_DOS_SIGNATURE ||
           dos.e_lfanew<sizeof dos || dos.e_lfanew>65536 ||
           !readImage(base+dos.e_lfanew,&nt,sizeof nt) || nt.Signature!=IMAGE_NT_SIGNATURE ||
           nt.FileHeader.Machine!=IMAGE_FILE_MACHINE_AMD64 || nt.OptionalHeader.Magic!=IMAGE_NT_OPTIONAL_HDR64_MAGIC ||
           nt.FileHeader.SizeOfOptionalHeader!=sizeof nt.OptionalHeader || nt.FileHeader.NumberOfSections>96)return;
        const auto table=base+dos.e_lfanew+sizeof nt;
        for(unsigned i=0;i<nt.FileHeader.NumberOfSections;++i) {
            IMAGE_SECTION_HEADER section{};
            if(!readImage(table+i*sizeof section,&section,sizeof section))return;
            if(std::memcmp(section.Name,".text\0\0",8)!=0)continue;
            const auto size=section.Misc.VirtualSize;
            const auto imageSize=nt.OptionalHeader.SizeOfImage;
            if(!(section.Characteristics&IMAGE_SCN_MEM_EXECUTE) || !size || size>128*1024*1024 ||
               section.VirtualAddress>=imageSize || size>imageSize-section.VirtualAddress)return;
            bytes.resize(size);
            if(!readImage(base+section.VirtualAddress,bytes.data(),size)){bytes.clear();return;}
            start=base+section.VirtualAddress;
            return;
        }
    }

    // The fingerprint covers the function body. Only the explicitly listed
    // PC-relative addresses may vary between builds.
    uintptr_t find(const Fingerprint& rule) const {
        if(bytes.size()<rule.size || !rule.prefixSize || rule.prefixSize>rule.size)return 0;
        uintptr_t match=0;
        for(size_t offset=0;offset<=bytes.size()-rule.size;) {
            const auto* candidate=static_cast<const unsigned char*>(
                std::memchr(bytes.data()+offset,rule.prefix[0],bytes.size()-rule.size-offset+1));
            if(!candidate)break;
            offset=static_cast<size_t>(candidate-bytes.data())+1;
            if(std::memcmp(candidate,rule.prefix,rule.prefixSize)!=0)continue;
            std::vector<unsigned char> normalized(candidate,candidate+rule.size);
            if(rule.detourInstructions &&
               std::memcmp(normalized.data()+rule.detourOffset,rule.detourInstructions,rule.detourSize)!=0 &&
               !restoreMapDetour(normalized,start+offset-1,rule,detourOwner))continue;
            for(size_t i=0;i<rule.relocationCount;++i) {
                if(size_t(rule.relocations[i])+4>rule.size)return 0;
                std::fill_n(normalized.data()+rule.relocations[i],4,0);
            }
            HCRYPTPROV provider=0;
            HCRYPTHASH hash=0;
            if(!CryptAcquireContextW(&provider,nullptr,nullptr,PROV_RSA_AES,CRYPT_VERIFYCONTEXT))return 0;
            std::array<unsigned char,32> digest{};
            DWORD size=static_cast<DWORD>(digest.size());
            const bool valid=CryptCreateHash(provider,CALG_SHA_256,0,0,&hash) &&
                CryptHashData(hash,normalized.data(),static_cast<DWORD>(normalized.size()),0) &&
                CryptGetHashParam(hash,HP_HASHVAL,digest.data(),&size,0) && size==digest.size();
            if(hash)CryptDestroyHash(hash);
            CryptReleaseContext(provider,0);
            if(!valid)return 0;
            if(digest!=rule.digest)continue;
            if(match)return 0;
            match=start+offset-1;
        }
        return match;
    }

    uintptr_t callTarget(uintptr_t address) const {
        if(address<start || address-start>bytes.size() || bytes.size()-(address-start)<5)return 0;
        const auto* instruction=bytes.data()+(address-start);
        if(*instruction!=0xe8)return 0;
        int32_t displacement=0;
        std::memcpy(&displacement,instruction+1,sizeof displacement);
        const auto target=int64_t(address-start)+5+displacement;
        return target>=0 && uint64_t(target)<bytes.size()?start+target:0;
    }
};

#endif
}

#ifndef AA_GAME_ATS
#include "ETS2CompatibilityData.h"
#endif
