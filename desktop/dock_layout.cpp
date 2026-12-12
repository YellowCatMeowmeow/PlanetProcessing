#include "dock_layout.h"
#include <QUuid>
#include <cmath>

namespace DockLayout {
QJsonArray rect(QRect r){return {r.x(),r.y(),r.width(),r.height()};}
QRect rect(QJsonValue v){
    const auto a=v.toArray();
    if(a.size()!=4)return {};
    for(auto i:a)if(qAbs(i.toDouble(1e8))>1e6)return {};
    return {a[0].toInt(),a[1].toInt(),a[2].toInt(),a[3].toInt()};
}
QRect migrate(QRect r,QRect saved,QRect screen){
    if(!screen.isValid())return r;
    if(!r.isValid())r=QRect(screen.topLeft()+QPoint(32,32),QSize(840,600));
    if(saved.isValid()&&saved!=screen){
        double sx=double(screen.width())/saved.width(),sy=double(screen.height())/saved.height();
        r=QRect(screen.x()+qRound((r.x()-saved.x())*sx),screen.y()+qRound((r.y()-saved.y())*sy),
                qRound(r.width()*sx),qRound(r.height()*sy));
    }
    r.setSize(r.size().expandedTo({280,180}).boundedTo(screen.size()));
    r.moveLeft(qBound(screen.left(),r.x(),screen.right()-r.width()+1));
    r.moveTop(qBound(screen.top(),r.y(),screen.bottom()-r.height()+1));
    return r;
}
QJsonObject tabs(QStringList ids){
    if(ids.isEmpty())return {};
    return {{"type","tabs"},{"panes",QJsonArray::fromStringList(ids)},{"active",ids.first()}};
}
QJsonObject split(QJsonObject a,QJsonObject b,bool horizontal,double ratio){
    if(a.isEmpty())return b;if(b.isEmpty())return a;
    return {{"type","split"},{"orientation",horizontal?"horizontal":"vertical"},
            {"weights",QJsonArray{ratio,1-ratio}},{"children",QJsonArray{a,b}}};
}
QJsonObject desktop(QString id,QString name){return {{"id",id},{"name",name},{"windows",QJsonArray()}};}
QStringList panes(QJsonObject tree){
    QStringList ids;
    for(auto id:tree["panes"].toArray())ids<<id.toString();
    for(auto node:tree["children"].toArray())ids<<panes(node.toObject());
    return ids;
}
QJsonObject factory(int preset){
    auto desk=tabs({"workspace-desk"}),library=tabs({"program-library"});
    QJsonArray desks{desktop("workspace-desk","自由桌面 A")};
    auto root=split(library,desk,true,.205);
    if(preset==1){
        root=desk;auto d=desks[0].toObject();
        d["windows"]=QJsonArray{QJsonObject{{"paneId","program-library"},{"rect",rect({12,16,290,520})}}};desks[0]=d;
    }else if(preset==2){
        root=split(library,split(tabs({"slot:image:0"}),tabs({"slot:tool:0"}),true,.65),true,.2);
        root=split(root,tabs({"processing-queue","processing-log"}),false,.77);
    }else if(preset==3)root=split(tabs({"slot:preview:0"}),desk,true,.5);
    else if(preset==4){
        desks<<desktop("desk-comparison","自由桌面 B");root=split(desk,tabs({"desk-comparison"}),true,.5);
    }else if(preset==5)root=split(library,tabs({"slot:image:0"}),true,.17);
    root=split(tabs({"workspace-toolbar"}),root,false,.058);
    return {{"format","PlanetProcessing layout"},{"version",1},{"root",root},{"desks",desks},
        {"hidden",QJsonArray()},{"floating",QJsonArray()},{"locked",false}};
}

namespace {
// One traversal for edits, pruning and validation. Carry weights with surviving children.
using Edit=std::function<QJsonObject(QJsonObject)>;
QJsonObject transform(QJsonObject node,const Edit& edit){
    if(node.isEmpty())return {};
    if(node["type"]=="tabs")return edit(node);
    auto old=node["children"].toArray(),weights=node["weights"].toArray();QJsonArray next,proportions;
    for(int i=0;i<old.size();++i){
        auto child=transform(old[i].toObject(),edit);if(child.isEmpty())continue;
        next<<child;proportions<<weights.at(i);
    }
    if(next.size()<2)return next.at(0).toObject();
    node["children"]=next;node["weights"]=proportions;return node;
}
void eachRoot(QJsonObject& layout,const std::function<void(QJsonObject&,QString)>& edit){
    auto main=layout["root"].toObject();edit(main,{});layout["root"]=main;
    QJsonArray floating;
    for(auto v:layout["floating"].toArray()){
        auto f=v.toObject(),root=f["root"].toObject();edit(root,f["hostId"].toString());
        if(!root.isEmpty()){f["root"]=root;floating<<f;}
    }
    layout["floating"]=floating;
}
void rewrite(QJsonObject& layout,const std::function<QString(QString)>& map){
    auto list=[&](QJsonArray a){
        QJsonArray out;for(auto v:a){auto id=map(v.toString());if(!id.isEmpty())out<<id;}return out;
    };
    eachRoot(layout,[&](QJsonObject& root,QString){
        root=transform(root,[&](QJsonObject n){
            auto ids=list(n["panes"].toArray());
            if(ids.isEmpty())return QJsonObject();
            n["panes"]=ids;if(!ids.contains(n["active"]))n["active"]=ids.at(0);return n;
        });
    });
    QJsonArray desks;
    for(auto v:layout["desks"].toArray()){
        auto d=v.toObject();QJsonArray windows;
        for(auto w:d["windows"].toArray()){
            auto entry=w.toObject();auto id=map(entry["paneId"].toString());if(id.isEmpty())continue;
            entry["paneId"]=id;windows<<entry;
        }
        d["windows"]=windows;desks<<d;
    }
    layout["desks"]=desks;layout["hidden"]=list(layout["hidden"].toArray());
}
}
void remap(QJsonObject& layout,const QHash<QString,QString>& map){
    eachRoot(layout,[&](QJsonObject& root,QString){
        root=transform(root,[&](QJsonObject n){
            auto current=n["active"].toString();n["active"]=map.value(current,current);return n;
        });
    });
    rewrite(layout,[&](QString id){return map.value(id,id);});
    auto desks=layout["desks"].toArray();
    for(int i=0;i<desks.size();++i){
        auto d=desks.at(i).toObject();auto key=d["active"].toString();
        if(map.contains(key)){d["active"]=map[key];desks[i]=d;}
    }
    layout["desks"]=desks;
    if(layout.contains("anchors")){
        auto old=layout["anchors"].toObject();QJsonObject updated;
        for(auto it=old.begin();it!=old.end();++it){
            auto a=it.value().toObject();auto key=a["target"].toString();
            if(map.contains(key))a["target"]=map[key];
            updated[map.value(it.key(),it.key())]=a;
        }
        layout["anchors"]=updated;
    }
}
bool validate(QJsonObject& l,const QSet<QString>& known,QString& error){
    error="布局格式、分区或窗格引用无效";
    if(l["format"]!="PlanetProcessing layout"||l["version"].toInt()!=1||!l["root"].isObject())return false;
    for(auto key:{"floating","hidden","desks"})if(l.contains(key)&&!l[key].isArray())return false;
    int budget=2048;QSet<QString> desks,hosts,seen;
    for(auto v:l["desks"].toArray()){
        auto d=v.toObject();auto id=d["id"].toString();
        if(id.isEmpty()||desks.contains(id)||--budget<0||!d["windows"].isArray())return false;
        desks.insert(id);
    }
    std::function<bool(QJsonObject,int)> check=[&](QJsonObject node,int depth){
        if(--budget<0||depth>32)return false;
        if(node["type"]=="tabs")return node["panes"].isArray()&&!node.contains("children");
        if(node["type"]!="split"||(node["orientation"]!="horizontal"&&node["orientation"]!="vertical"))return false;
        auto weights=node["weights"].toArray(),children=node["children"].toArray();
        if(children.size()!=weights.size()||children.isEmpty())return false;
        for(auto v:weights)if(!(v.toDouble()>0&&v.toDouble()<1e9))return false;
        for(auto v:children)if(!check(v.toObject(),depth+1))return false;
        return true;
    };
    auto main=l["root"].toObject();if(!main.isEmpty()&&!check(main,0))return false;
    for(auto v:l["floating"].toArray()){
        auto f=v.toObject();auto id=f["hostId"].toString();
        if(id.isEmpty()||hosts.contains(id)||!check(f["root"].toObject(),0))return false;
        hosts.insert(id);
    }
    for(auto v:l["desks"].toArray())for(auto w:v.toObject()["windows"].toArray())
        if(desks.contains(w.toObject()["paneId"].toString()))return false;
    bool ok=true;
    rewrite(l,[&](QString id){
        if(id.isEmpty()||id.size()>160||seen.contains(id)||--budget<0)ok=false;
        seen.insert(id);return known.contains(id)||desks.contains(id)?id:QString();
    });
    if(ok)error.clear();return ok;
}
Drop location(const QJsonObject& layout,const QString& pane){
    Drop pos;
    for(auto v:layout["desks"].toArray())for(auto w:v.toObject()["windows"].toArray())
        if(w.toObject()["paneId"]==pane)return {Free,v.toObject()["id"].toString(),{},-1,rect(w.toObject()["rect"])};
    if(layout["hidden"].toArray().contains(pane))return {Hide};
    auto copy=layout;
    eachRoot(copy,[&](QJsonObject& root,QString host){
        std::function<void(QJsonObject,Drop)> visit=[&](QJsonObject node,Drop anchor){
            auto ids=node["panes"].toArray();
            if(ids.contains(pane)){
                if(ids.size()==1)pos=anchor;
                else for(int i=0;i<ids.size();++i)if(ids[i]==pane)pos={Tab,ids.at(i?0:1).toString(),host,i};
            }
            auto children=node["children"].toArray();const bool horizontal=node["orientation"]=="horizontal";
            for(int i=0;i<children.size();++i){
                const auto sibling=i?i-1:1;
                auto neighbor=children.at(sibling).toObject();
                const auto weights=node["weights"].toArray();
                const double own=weights.at(i).toDouble(1);
                const double ratio=own/(own+weights.at(sibling).toDouble(1));
                visit(children[i].toObject(),{horizontal?(i?Right:Left):(i?Bottom:Top),panes(neighbor).value(0),host,-1,{},ratio});
            }
        };
        visit(root,{Tab,{},host});
    });
    return pos;
}
bool move(QJsonObject& layout,QString id,const Drop& d){
    if(id.isEmpty()||d.side==Invalid||(id==d.target&&d.side!=Tab))return false;
    auto next=layout;
    auto index=d.index;auto target=d.target;
    if(d.side==Tab){
        eachRoot(next,[&](QJsonObject& root,QString){
            transform(root,[&](QJsonObject n){
                auto a=n["panes"].toArray();
                if(a.contains(id)&&a.contains(target)){
                    for(int i=0;i<a.size();++i)if(a[i]==id&&index>i)--index;
                    if(id==target)for(auto v:a)if(v!=id){target=v.toString();break;}
                }
                return n;
            });
        });
        if(target==id)return false;
    }
    rewrite(next,[&](QString p){return id==p?QString():p;});
    bool done=false;
    if(d.side==Free){
        auto desks=next["desks"].toArray();
        for(int i=0;i<desks.size();++i){
            auto desk=desks[i].toObject();if(desk["id"]!=target)continue;
            auto windows=desk["windows"].toArray();
            windows<<QJsonObject{{"paneId",id},{"rect",rect(d.rect)},{"display","normal"},{"z",windows.size()}};
            desk["windows"]=windows;desks[i]=desk;done=true;
        }
        next["desks"]=desks;
    }else if(d.side==Hide){
        auto ids=next["hidden"].toArray();ids<<id;next["hidden"]=ids;done=true;
    }else if(d.side==Float){
        auto a=next["floating"].toArray();a<<QJsonObject{{"hostId",QUuid::createUuid().toString(QUuid::WithoutBraces)},
            {"root",tabs({id})},{"normalRect",rect(d.rect)}};next["floating"]=a;done=true;
    }else eachRoot(next,[&](QJsonObject& root,QString host){
        if(host!=d.host)return;
        auto insert=[&](QJsonObject n){
            if(!target.isEmpty()&&!n["panes"].toArray().contains(target))return n;
            done=true;
            if(n.isEmpty())return tabs({id});
            if(d.side==Tab){
                auto a=n["panes"].toArray();a.insert(index<0?a.size():qMin(qsizetype(index),a.size()),id);
                n["panes"]=a;n["active"]=id;return n;
            }
            const bool first=d.side==Left||d.side==Top,h=d.side==Left||d.side==Right;
            return first?split(tabs({id}),n,h,d.ratio):split(n,tabs({id}),h,1-d.ratio);
        };
        if(target.isEmpty()&&d.side==Tab&&!root.isEmpty())target=panes(root).first();
        root=target.isEmpty()?insert(root):transform(root,insert);
    });
    if(done)layout=next;return done;
}
}
