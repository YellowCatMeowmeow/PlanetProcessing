#pragma once
#include <filesystem>
#include <cstdint>
#include <algorithm>
#include <cwctype>
#include <fstream>
#include <optional>
#include <vector>
#include <sstream>
#include <string>

namespace pp {
struct SolarSequenceHints {
    struct Area {
        int x=0,y=0,w=0,h=0;
        bool valid() const {return w>0&&h>0;}
    };
    std::vector<size_t> originals; // one-based source indices after screening
    std::optional<size_t> reference; // zero-based
    std::optional<Area> validArea;

    static SolarSequenceHints read(const std::filesystem::path& path){
        SolarSequenceHints hints;
        auto extension=path.extension().wstring();
        std::transform(extension.begin(),extension.end(),extension.begin(),std::towlower);
        if(extension!=L".smslist")return hints;
        std::ifstream stream(path,std::ios::binary);
        std::string line;
        for(int n=0;n<16&&std::getline(stream,line);++n){
            if(n==0&&line.starts_with("\xef\xbb\xbf"))line.erase(0,3);
            if(!line.empty()&&line.back()=='\r')line.pop_back();
            if(line.empty())continue;
            if(line.front()!='#')break;
            if(line.starts_with("# pp-reference ")){
                size_t value=0;
                std::istringstream row(line.substr(15));
                if(row>>value;value&&(row>>std::ws).eof())hints.reference=value-1;
            }
            if(line.starts_with("# pp-originals ")){
                std::istringstream row(line.substr(15));
                size_t value=0;
                while(row>>value){
                    if(!value||value>UINT32_MAX){hints.originals.clear();break;}
                    hints.originals.push_back(value);
                }
            }
            if(line.starts_with("# pp-valid-area ")){
                Area value;
                std::istringstream row(line.substr(16));
                if(row>>value.x>>value.y>>value.w>>value.h;row&&value.x>=0&&value.y>=0&&value.w>=0&&value.h>=0)hints.validArea=value;
            }
        }
        return hints;
    }

    std::string header() const {
        std::ostringstream out;
        if(reference)out<<"# pp-reference "<<*reference+1<<'\n';
        if(validArea)out<<"# pp-valid-area "<<validArea->x<<' '<<validArea->y<<' '<<validArea->w<<' '<<validArea->h<<'\n';
        if(!originals.empty()){
            out<<"# pp-originals";
            for(auto value:originals)out<<' '<<value;
            out<<'\n';
        }
        return out.str();
    }
};
}
