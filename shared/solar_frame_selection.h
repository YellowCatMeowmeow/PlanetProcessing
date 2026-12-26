#pragma once
#include <charconv>
#include <stdexcept>
#include <string_view>
#include <utility>
#include <vector>

namespace pp {
// The stored ranges are one-based and inclusive. Parsed ranges are zero-based and half-open.
inline std::vector<std::pair<size_t,size_t>> parseSolarFrameRanges(std::string_view text,size_t count){
    std::vector<std::pair<size_t,size_t>> result;
    auto frame=[count](std::string_view number){
        size_t value=0;
        const auto end=number.data()+number.size();
        const auto parsed=std::from_chars(number.data(),end,value);
        if(parsed.ec!=std::errc()||parsed.ptr!=end||!value||value>count)
            throw std::runtime_error("筛帧清单含有无效帧号");
        return value;
    };
    while(!text.empty()){
        const auto comma=text.find(',');
        const auto part=text.substr(0,comma);
        const auto dash=part.find('-');
        const auto first=frame(part.substr(0,dash));
        const auto last=dash==part.npos?first:frame(part.substr(dash+1));
        if(last<first||(!result.empty()&&first<=result.back().second))
            throw std::runtime_error("筛帧清单的帧号范围须按顺序排列");
        result.emplace_back(first-1,last);
        if(comma==text.npos)break;
        text.remove_prefix(comma+1);
        if(text.empty())throw std::runtime_error("筛帧清单缺少帧号");
    }
    return result;
}
}
