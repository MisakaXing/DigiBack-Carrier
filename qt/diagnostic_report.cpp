#include "display_paths.h"
#include <QBuffer>
#include <QDateTime>
#include <QFile>
#include <QGuiApplication>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QPageSize>
#include <QPainter>
#include <QPdfWriter>
#include <QRect>
#include <QTextLayout>
#include <QVector>

#include <cstdio>

namespace {
constexpr int Left=44, Right=551, Bottom=778;
const QColor Ink("#18283d"), Sub("#4e5d73"), Faint("#67768a"), Line("#dce4ef");
const QColor Paper("#f1f5fa"), Pale("#f8fafc");

QFont font(int size,bool bold=false){
    QFont result;
    result.setFamilies({"WenQuanYi Zen Hei","PingFang SC","Heiti SC","Sans Serif"});
    result.setPixelSize(size);
    result.setWeight(bold?QFont::DemiBold:QFont::Normal);
    return result;
}

struct Status {
    QString label;
    QColor foreground, background;
};

Status status(const QString &value){
    if(value=="pass")return {"通过",QColor("#106448"),QColor("#e8f6ef")};
    if(value=="fail")return {"异常",QColor("#a13242"),QColor("#fff0f1")};
    return {"已跳过",QColor("#4e6075"),QColor("#eff3f8")};
}

QStringList wrapped(const QString &detail){
    QStringList result;
    QTextOption option;
    option.setWrapMode(QTextOption::WrapAtWordBoundaryOrAnywhere);
    for(const auto &paragraph:detail.split('\n')){
        if(paragraph.isEmpty()){result.append(QString());continue;}
        QTextLayout layout(paragraph,font(10));
        layout.setTextOption(option);
        layout.beginLayout();
        for(auto line=layout.createLine();line.isValid();line=layout.createLine()){
            line.setLineWidth(Right-280);
            result.append(paragraph.mid(line.textStart(),line.textLength()).trimmed());
        }
        layout.endLayout();
    }
    return result;
}

struct Row {
    QString name, state;
    QStringList detail;
    int height() const{return qMax(25,10+13*int(detail.size()));}
};
struct Table { QString title; int top; QVector<Row> rows; };
struct Page { QString title; QVector<Table> tables; int directoryTop=-1; };

QVector<Page> arrange(const QJsonArray &results){
    QVector<Page> pages{{"硬件自检报告",{},-1}};
    int y=294;
    for(const auto &section:QList<QPair<QString,QString>>{
            {"board","本机与系统"},{"manual","手动确认"},{"external","可选外设"}}){
        QVector<Row> rows;
        for(const auto &item:results){
            const auto record=item.toObject();
            if(record["group"].toString()!=section.first)continue;
            const auto lines=wrapped(DisplayPaths::text(record["detail"].toString()));
            for(int first=0;first<lines.size();first+=20)
                rows.append({first==0?record["name"].toString():"续上项",record["status"].toString(),
                             lines.mid(first,20)});
        }
        if(rows.isEmpty())continue;
        const QString title=section.first=="board"?"本机与系统":"交互与外设";
        if(section.first!="board"&&pages.size()==1){
            pages.append({title,{},-1});
            y=128;
        }else if(section.first!="board"&&pages.back().title=="本机与系统"){
            pages.back().title="检测详情";
        }
        bool newSection=true;
        for(const auto &row:rows){
            if(y+(newSection?47:0)+row.height()>Bottom){
                pages.append({title,{},-1});
                y=128;
                newSection=true;
            }
            if(newSection){
                pages.back().tables.append({section.second,y,{}});
                y+=47;
                newSection=false;
            }
            pages.back().tables.back().rows.append(row);
            y+=row.height();
        }
        y+=25;
    }
    if(y+56>Bottom){
        pages.append({"报告归档",{},-1});
        y=134;
    }
    pages.back().directoryTop=y;
    return pages;
}

void text(QPainter &paint,const QRect &area,const QString &value,int size=10,bool bold=false,
          const QColor &color=Ink,Qt::Alignment align=Qt::AlignLeft){
    paint.setFont(font(size,bold));
    paint.setPen(color);
    paint.drawText(area,align|Qt::AlignVCenter,value);
}

void box(QPainter &paint,const QRect &area,const QColor &color,int radius=7){
    paint.setBrush(color);
    paint.setPen(Qt::NoPen);
    paint.drawRoundedRect(area,radius,radius);
}

void rule(QPainter &paint,int y){
    paint.setPen(QPen(Line,.6));
    paint.drawLine(Left,y,Right,y);
}

void reportHeader(QPainter &paint,const QJsonObject &report,const QJsonArray &rows){
    const auto finished=QDateTime::fromString(report["finished_at"].toString(),Qt::ISODate);
    const QString date=finished.toString("yyyy-MM-dd HH:mm:ss");
    const int offsetMinutes=finished.offsetFromUtc()/60;
    const int magnitude=qAbs(offsetMinutes);
    const QString zone=offsetMinutes==0?QStringLiteral("UTC"):
        QString("UTC%1%2:%3").arg(offsetMinutes<0?'-':'+').arg(magnitude/60,2,10,QChar('0'))
                                             .arg(magnitude%60,2,10,QChar('0'));
    text(paint,{Left,118,Right-Left,18},"本机检测结果与诊断记录",11,false,Sub);
    box(paint,{Left,148,Right-Left,59},Pale);
    const QList<QPair<QString,QString>> fields{
        {"设备","泰山派 1F / RK3566"},{"系统版本",report["version"].toString()},
        {"测试时间（"+zone+"）",date}};
    for(int i=0;i<fields.size();++i){
        const int x=Left+14+i*(Right-Left)/3;
        text(paint,{x,157,151,17},fields[i].first,9,true,Sub);
        text(paint,{x,175,151,20},fields[i].second,11,true);
    }
    const QStringList states{"pass","fail","skip"};
    const int width=(Right-Left-18)/3;
    for(int i=0;i<states.size();++i){
        int count=0;
        for(const auto &row:rows)count+=row.toObject()["status"].toString()==states[i];
        const auto tag=status(states[i]);
        const int x=Left+i*(width+9);
        box(paint,{x,219,width,57},tag.background);
        text(paint,{x+13,224,72,48},QString::number(count),23,true,tag.foreground);
        text(paint,{x+74,226,width-87,44},tag.label,11,true,tag.foreground,Qt::AlignRight);
    }
}

void drawTable(QPainter &paint,const Table &table){
    int y=table.top;
    text(paint,{Left,y,Right-Left,20},table.title,15,true);
    y+=24;
    box(paint,{Left,y,Right-Left,23},Paper,5);
    text(paint,{56,y,140,23},"检测项目",10,true,Sub);
    text(paint,{201,y,47,23},"结果",10,true,Sub,Qt::AlignHCenter);
    text(paint,{273,y,Right-273,23},"检测记录",10,true,Sub);
    y+=23;
    for(const auto &row:table.rows){
        const int height=row.height();
        const auto tag=status(row.state);
        if(row.state=="fail")box(paint,{Left,y,Right-Left,height},QColor("#fffafa"),0);
        text(paint,{56,y,140,height},row.name,10,true);
        const int pillY=y+(height-15)/2;
        box(paint,{201,pillY,47,15},tag.background);
        text(paint,{201,pillY,47,15},tag.label,9,true,tag.foreground,Qt::AlignHCenter);
        const int detailTop=y+(height-int(row.detail.size())*13)/2;
        for(int i=0;i<row.detail.size();++i)
            text(paint,{273,detailTop+i*13,Right-273,13},row.detail[i],10,false,Sub);
        y+=height;
        rule(paint,y);
    }
}
}

int main(int argc,char **argv){
    QGuiApplication app(argc,argv);
    QFile input;
    if(!input.open(stdin,QIODevice::ReadOnly))return 1;
    const auto report=QJsonDocument::fromJson(input.readAll()).object();
    const auto results=report["results"].toArray();
    if(results.isEmpty()||!QDateTime::fromString(report["finished_at"].toString(),Qt::ISODate).isValid())return 1;
    const auto pages=arrange(results);
    QByteArray pdf;
    QBuffer buffer(&pdf);
    if(!buffer.open(QIODevice::WriteOnly))return 1;
    {
        QPdfWriter writer(&buffer);
        writer.setResolution(72);
        writer.setPageSize(QPageSize(QPageSize::A4));
        writer.setPageMargins(QMarginsF(0,0,0,0));
        writer.setTitle("DigiBack Carrier 硬件自检报告");
        writer.setCreator("DigiBack Carrier");
        QPainter paint(&writer);
        if(!paint.isActive())return 1;
        for(int i=0;i<pages.size();++i){
            if(i&&!writer.newPage())return 1;
            const auto &page=pages[i];
            box(paint,{Left,36,4,15},QColor("#1c67c6"),2);
            text(paint,{Left+12,36,Right-Left,15},"DigiBack Carrier",11,true);
            rule(paint,66);
            text(paint,{Left,80,Right-Left,34},page.title,i?25:30,true);
            if(i==0)reportHeader(paint,report,results);
            for(const auto &table:page.tables)drawTable(paint,table);
            if(page.directoryTop>=0){
                const int y=page.directoryTop;
                box(paint,{Left,y,Right-Left,56},Pale);
                text(paint,{Left+14,y+9,Right-Left-28,15},"保存目录",9,true,Sub);
                text(paint,{Left+14,y+27,Right-Left-28,17},DisplayPaths::internalLabel+"/Test_Results",11,true);
            }
            rule(paint,789);
            text(paint,{Left,800,200,14},"硬件自检报告",9,false,Faint);
            text(paint,{Right-80,800,80,14},QString("%1 / %2").arg(i+1).arg(pages.size()),
                 9,false,Sub,Qt::AlignRight);
        }
        if(!paint.end())return 1;
    }
    QFile output;
    if(!output.open(stdout,QIODevice::WriteOnly))return 1;
    return output.write(pdf)==pdf.size()&&output.flush()?0:1;
}
