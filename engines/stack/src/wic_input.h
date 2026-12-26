#pragma once
#include <windows.h>
#include <wincodec.h>
#include <wrl/client.h>
#include <filesystem>
#include <fstream>
#include <vector>

namespace sms {
// Small stacked TIFFs often have thousands of strips with metadata at EOF.
// Avoid repeated disk seeks. The caller owns the buffer for the entire frame
// decode because IWICStream::InitializeFromMemory does not copy its contents.
inline HRESULT openWicInput(IWICImagingFactory* factory,const std::filesystem::path& path,
                            IWICBitmapDecoder** decoder,std::vector<BYTE>* buffer){
    using Microsoft::WRL::ComPtr;
    if(buffer&&(_wcsicmp(path.extension().c_str(),L".tif")==0||_wcsicmp(path.extension().c_str(),L".tiff")==0)){
        std::error_code ec;
        const auto bytes=std::filesystem::file_size(path,ec);
        if(!ec&&bytes&&bytes<=16*1024*1024){
            buffer->resize(size_t(bytes));
            std::ifstream file(path,std::ios::binary);
            ComPtr<IWICStream> input;
            if(file.read(reinterpret_cast<char*>(buffer->data()),std::streamsize(bytes))&&
               SUCCEEDED(factory->CreateStream(&input))&&
               SUCCEEDED(input->InitializeFromMemory(buffer->data(),DWORD(bytes)))&&
               SUCCEEDED(factory->CreateDecoderFromStream(input.Get(),nullptr,WICDecodeMetadataCacheOnDemand,decoder)))
                return S_OK;
        }
    }
    return factory->CreateDecoderFromFilename(path.c_str(),nullptr,GENERIC_READ,WICDecodeMetadataCacheOnDemand,decoder);
}
}
