#include "../qt/operation_feedback.h"
#include <iostream>
#include <stdexcept>

static void delay(int ms){
    QEventLoop loop;
    QTimer::singleShot(ms,&loop,&QEventLoop::quit);
    loop.exec();
}

int main(int argc,char **argv){
    QApplication app(argc,argv);
    if(app.platformName()!="xcb"){
        std::cerr<<"Run this pixel test with an X11 display and QT_QPA_PLATFORM=xcb."<<std::endl;
        return 1;
    }
    app.setQuitOnLastWindowClosed(false);
    QWidget page;
    page.setWindowFlag(Qt::FramelessWindowHint);
    page.setObjectName("cornerProbePage");
    page.setAttribute(Qt::WA_StyledBackground);
    page.showFullScreen();
    bool allGood=true;
    for(bool light:{false,true}){
        page.setProperty("lightTheme",light);
        page.setStyleSheet(QString("QWidget#cornerProbePage{background:#29588a;}"
            "QWidget#dialogCard{background:%1;border:1px solid %2;border-radius:32px;}"
            "QLabel{background:transparent;color:%3;}")
            .arg(light?"#f3f5fa":"#252830",light?"#c2cbda":"#606978",light?"#172a41":"#e9edf2"));
        page.raise();
        delay(120);
        auto *screen=page.screen();
        const auto background=screen->grabWindow(0).toImage();
        const auto check=[&](QWidget &card,const char *name){
            delay(170);
            const auto actual=screen->grabWindow(0).toImage();
            const auto area=QRect(card.mapToGlobal({0,0}),card.size()).adjusted(1,1,-2,-2);
            const auto points={area.topLeft(),area.topRight(),area.bottomLeft(),area.bottomRight()};
            int corners=0;
            for(auto p:points){
                if(!actual.rect().contains(p)||!background.rect().contains(p))
                    throw std::runtime_error("Dialog outside X screen");
                if(actual.pixel(p)==background.pixel(p))++corners;
            }
            const bool center=actual.pixel(area.center())!=background.pixel(area.center());
            std::cout<<(light?"light":"dark")<<" "<<name<<" corners="<<corners<<" center="<<center<<std::endl;
            allGood=allGood&&corners==4&&center;
        };
        auto *format=new TouchSettings::OperationDialog(&page,"格式化机内照片卷",
            "照片和导出文件将永久删除。","格式化",[](TouchSettings::OperationDialog *card){
                card->loading("正在格式化并重新挂载…");
            });
        format->open();
        check(*format,"format-confirm");
        for(auto *button:format->findChildren<QPushButton*>())
            if(button->text()=="格式化")button->click();
        check(*format,"format-loading");
        format->finish(true,"格式化完成");
        check(*format,"format-success");
        format->finish(false,"格式化失败");
        check(*format,"format-failure");
        format->close();
        delay(100);
        for(const auto &name:{"连接 Wi-Fi","照片工具","选择 RAW 元数据"}){
            TouchSettings::CardDialog card(&page,QString::fromUtf8(name),640);
            card.body->addWidget(new QLabel("Card content"));
            auto *button=new QPushButton("关闭");
            button->setMinimumHeight(69);
            card.body->addWidget(button);
            card.open();
            check(card,name);
            card.close();
            delay(85);
        }
    }
    return allGood?0:2;
}
