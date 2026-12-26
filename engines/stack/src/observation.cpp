#include "observation.h"
#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cwctype>

namespace sms {
namespace {
constexpr uint64_t ticksPerSecond=10000000ULL;
constexpr uint64_t maxTicks=3155378975999999999ULL;
constexpr auto epoch=std::chrono::sys_days{std::chrono::year{1}/1/1};
const std::array timeKeys{"DATE-OBS","TIME-OBS","DATE-BEG","DATE-AVG","DATE-END","TIMESYS","TIMEUNIT","EXPTIME"};
const std::array identityKeys{"OBJECT","FILTER","INSTRUME","TELESCOP","OBSERVER"};
template<size_t N> bool contains(const std::array<const char*,N>& keys,const std::string& key){
    return std::find(keys.begin(),keys.end(),key)!=keys.end();
}
std::string textValue(const std::map<std::string,std::string>& values,const std::string& key){
    const auto item=values.find(key);
    if(item==values.end())return {};
    const auto& v=item->second;
    if(v.empty()||v.front()!='\'')return v;
    std::string s;
    for(size_t i=1;i<v.size();++i){
        if(v[i]=='\''){
            if(i+1==v.size()||v[i+1]!='\'')break;
            ++i;
        }
        s+=v[i];
    }
    s.erase(s.find_last_not_of(' ')+1);
    return s;
}
uint64_t isoTicks(std::string value){
    if(!value.empty()&&value.back()=='Z')value.pop_back();
    int utcOffset=0;
    if(value.size()>=25){
        const auto pos=value.size()-6;
        if((value[pos]=='+'||value[pos]=='-')&&value[pos+3]==':'){
            for(auto i:{pos+1,pos+2,pos+4,pos+5})if(value[i]<'0'||value[i]>'9')return 0;
            const int hour=(value[pos+1]-'0')*10+value[pos+2]-'0',minute=(value[pos+4]-'0')*10+value[pos+5]-'0';
            if(hour>14||minute>59||(hour==14&&minute))return 0;
            utcOffset=(value[pos]=='+'?1:-1)*(hour*60+minute)*60;
            value.resize(pos);
        }
    }
    if(value.size()<19 || value[4]!='-' || value[7]!='-' || (value[10]!='T'&&value[10]!=' ') || value[13]!=':' || value[16]!=':')return 0;
    const auto digits=[&](size_t pos,int length){
        int n=0;
        for(int j=0;j<length;++j){char c=value[pos+j];if(c<'0'||c>'9')return -1;n=n*10+c-'0';}
        return n;
    };
    const int yr=digits(0,4),mo=digits(5,2),day=digits(8,2),h=digits(11,2),m=digits(14,2),s=digits(17,2);
    if(yr<1||mo<1||day<1||h<0||h>23||m<0||m>59||s<0||s>59)return 0;
    const auto date=std::chrono::year{yr}/unsigned(mo)/unsigned(day);
    if(!date.ok())return 0;
    uint64_t fraction=0;
    if(value.size()>19){
        if(value[19]!='.'||value.size()==20)return 0;
        for(size_t i=20;i<value.size();++i){
            if(value[i]<'0'||value[i]>'9')return 0;
            if(i<27)fraction=fraction*10+value[i]-'0';
            if(i==27&&value[i]>='5')++fraction;
        }
        for(size_t i=value.size();i<27;++i)fraction*=10;
    }
    const uint64_t days=(std::chrono::sys_days{date}-epoch).count();
    const int64_t totalSeconds=int64_t(days*86400+h*3600+m*60+s)-utcOffset;
    if(totalSeconds<0)return 0;
    const uint64_t t=uint64_t(totalSeconds)*ticksPerSecond+fraction;
    return t<=maxTicks?t:0;
}
std::string card(std::string key,const std::string& value){
    key.resize(8,' ');key+="= '"+value+"'";key.resize(80,' ');return key;
}
}
bool isFitsPath(const std::filesystem::path& p){
    auto ext=p.extension().wstring();
    std::transform(ext.begin(),ext.end(),ext.begin(),[](wchar_t c){return wchar_t(std::towlower(c));});
    return ext==L".fits"||ext==L".fit"||ext==L".fts";
}
bool observationKeyword(const std::string& key){return contains(timeKeys,key)||contains(identityKeys,key);}
bool validUtcTicks(uint64_t t){return t>0&&t<=maxTicks;}
uint64_t parseUtc(const std::string& iso){return isoTicks(iso);}
std::string utcString(uint64_t t){
    if(!validUtcTicks(t))return {};
    const auto seconds=t/ticksPerSecond;
    const std::chrono::year_month_day date{epoch+std::chrono::days{int(seconds/86400)}};
    char buf[40];std::snprintf(buf,sizeof buf,"%04d-%02u-%02uT%02u:%02u:%02u.%07u",int(date.year()),unsigned(date.month()),
        unsigned(date.day()),unsigned(seconds/3600%24),unsigned(seconds/60%60),unsigned(seconds%60),unsigned(t%ticksPerSecond));
    return buf;
}
Observation observationFromCards(const std::map<std::string,std::string>& v,std::vector<std::string> cards){
    Observation obs;obs.cards=std::move(cards);obs.object=textValue(v,"OBJECT");
    auto scale=textValue(v,"TIMESYS");
    if(!scale.empty()&&scale!="UTC")return obs;
    obs.ticks=isoTicks(textValue(v,"DATE-AVG"));
    if(obs.ticks){obs.basis="DATE-AVG";return obs;}
    auto begin=isoTicks(textValue(v,"DATE-BEG"));
    std::string startKey="DATE-BEG";
    if(!begin){
        auto start=textValue(v,"DATE-OBS");
        if(start.size()==10)start+="T"+textValue(v,"TIME-OBS");
        begin=isoTicks(start);startKey="DATE-OBS";
    }
    if(!begin)return obs;
    const auto end=isoTicks(textValue(v,"DATE-END"));
    if(end>=begin){obs.ticks=begin+(end-begin)/2;obs.basis=startKey+"/DATE-END";return obs;}
    const auto exp=textValue(v,"EXPTIME");
    if(!exp.empty()){
        char* tail=nullptr;const auto seconds=std::strtod(exp.c_str(),&tail);
        if(tail!=exp.c_str()&&*tail=='\0'&&std::isfinite(seconds)&&seconds>=0&&seconds<=double(maxTicks-begin)/(ticksPerSecond*.5)){
            const auto delta=uint64_t(std::llround(seconds*(ticksPerSecond*.5)));
            if(delta<=maxTicks-begin){obs.ticks=begin+delta;obs.basis=startKey+"+EXPTIME/2";return obs;}
        }
    }
    obs.ticks=begin;obs.basis=startKey;return obs;
}
Observation referenceObservation(const Observation& original,uint64_t ticks,const std::string& basis){
    Observation result;result.object=original.object;
    for(const auto& c:original.cards){
        auto key=c.substr(0,8);key.erase(key.find_last_not_of(' ')+1);
        if(contains(identityKeys,key))result.cards.push_back(c);
    }
    const auto utc=utcString(ticks);
    if(!utc.empty()){
        result.ticks=ticks;result.basis=basis;
        result.cards.push_back(card("DATE-OBS",utc));
        result.cards.push_back(card("DATE-AVG",utc));
        result.cards.push_back(card("TIMESYS","UTC"));
    }
    return result;
}
Observation spanObservation(const Observation& identity,uint64_t first,uint64_t last,
                            uint64_t reference,const std::string& basis){
    auto result=referenceObservation(identity,0,{});
    if(!validUtcTicks(first)||!validUtcTicks(last)||first>last||!validUtcTicks(reference))return result;
    result.ticks=reference;result.basis=basis;
    result.cards.push_back(card("DATE-OBS",utcString(first)));
    result.cards.push_back(card("DATE-BEG",utcString(first)));
    result.cards.push_back(card("DATE-END",utcString(last)));
    result.cards.push_back(card("DATE-AVG",utcString(result.ticks)));
    result.cards.push_back(card("TIMESYS","UTC"));
    std::string note="HISTORY DATE-AVG: "+basis;
    note.resize(80,' ');result.cards.push_back(note);
    return result;
}
Observation spanObservation(const Observation& identity,uint64_t first,uint64_t last){
    if(first>last)return referenceObservation(identity,0,{});
    auto result=spanObservation(identity,first,last,first+(last-first)/2,"midpoint of contributing frame timestamps");
    if(result.ticks){
        std::string originalNote="HISTORY DATE-AVG is the midpoint of the contributing frame timestamp span.";
        originalNote.resize(80,' ');
        result.cards.back()=std::move(originalNote);
    }
    return result;
}
}
