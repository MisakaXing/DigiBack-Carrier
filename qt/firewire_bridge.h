#pragma once
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QRegularExpression>
#include <QString>
#include <sys/stat.h>

// A local IEEE1394 controller is not an attached camera. Bind the cdev to the
// expected physical controller; fw0 is not a stable allocation.
namespace FirewireBridge {
enum class State { Unknown, Missing, Driver, Node, Ready };
inline QString text(State state) {
    switch(state) {
    case State::Missing: return QStringLiteral("未检测到 VT6315N 火线桥");
    case State::Driver: return QStringLiteral("已检测到火线桥，但 OHCI 驱动未就绪");
    case State::Node: return QStringLiteral("火线桥已绑定驱动，但本地设备节点不可用");
    case State::Ready: return QStringLiteral("VT6315N · 就绪");
    default: return QStringLiteral("无法确认火线桥状态");
    }
}
inline QString read(const QString &path) {
    QFile f(path); if(!f.open(QIODevice::ReadOnly))return {};
    return QString::fromLatin1(f.read(128)).trimmed();
}
struct Report {
    State state=State::Unknown;
    QString model, revision, link;
};
inline QString pcieLink(const QString &speed,const QString &width) {
    static const QRegularExpression rate(QRegularExpression::anchoredPattern(
        QStringLiteral("(2\\.5|5(?:\\.0)?|8(?:\\.0)?|16(?:\\.0)?|32(?:\\.0)?|64(?:\\.0)?|128(?:\\.0)?) GT/s(?: PCIe)?")));
    const auto match=rate.match(speed);
    bool goodWidth=false;
    const int lanes=width.toInt(&goodWidth);
    if(!match.hasMatch()||!goodWidth||lanes<=0||lanes>32)return {};
    const double rates[]={2.5,5,8,16,32,64,128};
    for(int i=0;i<7;++i)
        if(match.captured(1).toDouble()==rates[i])return QString("PCIe Gen%1 x%2").arg(i+1).arg(lanes);
    return {};
}
inline Report probe(const QString &sys,const QString &dev,bool details) {
    const QDir pci(sys+"/bus/pci/devices"), fire(sys+"/bus/firewire/devices");
    if(!pci.exists()||!pci.isReadable())return {};
    Report best;
    best.state=State::Missing;
    bool incomplete=false;
    for(const auto &p:pci.entryInfoList(QDir::Dirs|QDir::NoDotAndDotDot)) {
        const QString base=p.absoluteFilePath(),vendor=read(base+"/vendor"),device=read(base+"/device");
        if(vendor.isEmpty()||device.isEmpty()){incomplete=true;continue;}
        if(vendor!="0x1106"||device!="0x3403")continue;
        State state=State::Driver;
        const QString driver=QFileInfo(base+"/driver").canonicalFilePath();
        if(!driver.isEmpty()&&QFileInfo(driver).fileName()=="firewire_ohci"){
            state=State::Node;
            const QString bridgePath=p.canonicalFilePath();
            for(const auto &node:fire.entryInfoList(QDir::Dirs|QDir::NoDotAndDotDot)) {
                static const QRegularExpression nodeName(QStringLiteral("^fw[0-9]+$"));
                if(bridgePath.isEmpty()||!nodeName.match(node.fileName()).hasMatch()||
                   !node.canonicalFilePath().startsWith(bridgePath+'/')||read(node.absoluteFilePath()+"/is_local")!="1")continue;
                const QString path=dev+'/'+node.fileName();
                struct stat st{};
                if(::stat(QFile::encodeName(path).constData(),&st)==0&&S_ISCHR(st.st_mode)&&
                   QFileInfo(path).isReadable()&&QFileInfo(path).isWritable()){state=State::Ready;break;}
            }
        }
        if(state>best.state){
            best={state,{},{},{}};
            if(details){
                best.model=QStringLiteral("VT6315N");
                const QString rev=read(base+"/revision");
                static const QRegularExpression revPattern(QStringLiteral("^0x([a-fA-F0-9]{2})$"));
                const auto match=revPattern.match(rev);
                if(match.hasMatch())best.revision=QStringLiteral("Rev ")+match.captured(1).toUpper();
                best.link=pcieLink(read(base+"/current_link_speed"),read(base+"/current_link_width"));
                // The endpoint may have disappeared while sampling its attributes.
                if(read(base+"/vendor")!=vendor||read(base+"/device")!=device)return {};
            }
        }
        if(state==State::Ready)return best;
    }
    if(best.state==State::Missing&&incomplete)best.state=State::Unknown;
    return best;
}
inline Report report(const QString &sys=QStringLiteral("/sys"),const QString &dev=QStringLiteral("/dev")) {
    return probe(sys,dev,true);
}
inline State inspect(const QString &sys=QStringLiteral("/sys"),const QString &dev=QStringLiteral("/dev")) {
    return probe(sys,dev,false).state;
}
inline bool definitelyUnavailable(State state){
    return state==State::Missing||state==State::Driver||state==State::Node;
}
}
