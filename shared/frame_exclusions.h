#pragma once

#include <algorithm>
#include <charconv>
#include <climits>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <string>
#include <vector>

namespace pp {
inline constexpr char excludedFramesFileName[]="excluded-frames.txt";

// Both engine entry points accept one zero-based source frame index per line.
inline std::vector<uint32_t> readExcludedFrames(const std::filesystem::path& path){
    std::ifstream file(path);
    if(!file)throw std::runtime_error("Cannot open excluded frame list");
    std::vector<uint32_t> frames;
    for(std::string line;std::getline(file,line);){
        const auto first=line.find_first_not_of(" \t\r");
        if(first==std::string::npos)continue;
        const auto* end=line.data()+line.find_last_not_of(" \t\r")+1;
        uint32_t index=0;
        const auto parsed=std::from_chars(line.data()+first,end,index);
        if(parsed.ec!=std::errc{}||parsed.ptr!=end||index>uint32_t(INT_MAX))
            throw std::runtime_error("Excluded frame indexes must be nonnegative integers");
        frames.push_back(index);
    }
    if(!file.eof()||file.bad())throw std::runtime_error("Cannot read excluded frame list");
    std::sort(frames.begin(),frames.end());
    frames.erase(std::unique(frames.begin(),frames.end()),frames.end());
    return frames;
}
}
