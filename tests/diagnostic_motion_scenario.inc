// Included by touch_shell.cpp after creating the production touch shell.
if(app.arguments().contains("--diagnostic-motion")){
    QFile helper(photos.filePath("diagnostics-fixture.py"));
    check(helper.open(QIODevice::WriteOnly),"diagnostic fixture");
    helper.write(R"PY(import json,sys
if sys.argv[1]=="list-reports":
    for i in range(64):
        print(json.dumps(dict(event="report-entry",date="2026-12-09T09:00:00",medium="internal",name=f"Report-{i:03d}.json",severity=("pass","skip","fail")[i%3])))
else:
    lines=[f"{i:03d}  Test record " + ("ABC "*(1+i%8)) for i in range(500)]
    print(json.dumps(dict(event="report-detail",text="\n".join(lines))))
)PY");
    helper.close();
    qputenv("PHASEONE_DIAGNOSTICS_HELPER",helper.fileName().toUtf8());
    auto click=[&](QString label){
        for(auto *b:root->findChildren<QAbstractButton*>())
            if(b->isVisible()&&(b->text()==label||b->accessibleName()==label)){b->click();wait(220);return;}
        throw std::runtime_error(("missing visible button "+label).toStdString());
    };
    for(auto *sc:root->findChildren<QShortcut*>())if(sc->key()==QKeySequence("Ctrl+Down"))QMetaObject::invokeMethod(sc,"activated");
    checkEventually([&]{return root->property("currentPage")=="settings";},"open Settings");
    for(bool light:{false,true}){
        click("显示与亮度");
        if(prefs.value("lightTheme",false).toBool()!=light)click("浅色界面");
        check(root->property("lightTheme").toBool()==light,"production theme");
        if(app.arguments().contains("--reverse-diagnostic")&&!prefs.value("reverse",false).toBool()){
            QWidget *wheel=nullptr;
            for(auto *w:root->findChildren<QWidget*>("settingsOptionWheel"))
                if(w->isVisible()&&w->accessibleName()==QString::fromUtf8("显示方向"))wheel=w;
            check(wheel,"production orientation control");
            const auto p=wheel->rect().center(),q=p-QPoint(0,58);
            sendTouch(wheel,QEvent::TouchBegin,p);sendTouch(wheel,QEvent::TouchUpdate,q);sendTouch(wheel,QEvent::TouchEnd,q);
            checkEventually([&]{return prefs.value("reverse",false).toBool()&&wheel->isEnabled();},"inverted software orientation");
        }
        click("开发者");click("诊断记录");
        auto *history=qobject_cast<QDialog*>(QApplication::activeModalWidget());
        check(history&&history->windowTitle()=="诊断记录","production diagnostic action");
        auto *list=history->findChild<QListWidget*>("diagnosticReportList");
        auto *doc=history->findChild<QTextBrowser*>("diagnosticReportDetail");
        checkEventually([&]{return list&&list->count()==64;},"long history fixture");
        auto sweep=[&](QAbstractScrollArea *area){
            auto *v=area->viewport();auto *bar=area->verticalScrollBar();
            auto *sc=QScroller::scroller(v);
            auto sample=[&]{
                // Observe the presented window backing store, NOT widget->grab()
                // (which calls render() and could repaint a stale broken frame).
                const auto point=v->mapTo(history,QPoint(0,0));
                auto frame=history->screen()->grabWindow(history->winId(),point.x(),point.y(),v->width(),v->height()).toImage();
                check(!frame.isNull(),"window readback unsupported");
                frame=frame.scaled(120,80);
                int black=0;QSet<QRgb> colors;int contrast=0;
                for(int y=0;y<80;++y)for(int x=0;x<120;++x){
                    auto p=frame.pixelColor(x,y);colors.insert(p.rgb());
                    if(x>0&&qAbs(qGray(frame.pixel(x-1,y))-qGray(p.rgb()))>9)++contrast;
                    black+=std::max({p.red(),p.green(),p.blue()})<13;
                }
                check(colors.size()>4&&contrast>=4,"diagnostic viewport contains differentiated record content, not a flat theme-colored surface");
                check(black<120*80/8,"large black region during diagnostic scroll");
                return frame;
            };
            for(int sign:{-1,1}){
                sc->stop();
                bar->setValue(sign<0?0:bar->maximum()/2);wait(120);
                const int origin=bar->value();QPoint p=v->rect().center(),q=p;
                QImage previous=sample();int changed=0;
                sendTouch(v,QEvent::TouchBegin,p);
                for(int i=1;i<=8;++i){
                    q=p+QPoint(0,sign*15*i);sendTouch(v,QEvent::TouchUpdate,q);wait(22);
                    auto frame=sample();changed+=frame!=previous;previous=frame;
                }
                // Do not insert a synchronous framebuffer read between the final movement
                // and release; slow hosts otherwise suppress fling velocity.
                for(int i=1;i<=4;++i){q+=QPoint(0,sign*24);sendTouch(v,QEvent::TouchUpdate,q);wait(9);}
                const int release=bar->value();
                sendTouch(v,QEvent::TouchEnd,q);
                QElapsedTimer coastTimer;coastTimer.start();
                QImage previousCoast=sample(); const int coastOrigin=bar->value();
                int distinct=0,lastCoastOffset=coastOrigin;
                while(distinct<2&&coastTimer.elapsed()<450){
                    wait(9);const int offset=bar->value();auto frame=sample();
                    if(frame!=previousCoast&&offset!=lastCoastOffset){++distinct;lastCoastOffset=offset;previousCoast=frame;}
                }
                qInfo()<<"diag-motion"<<light<<area->objectName()<<sign<<origin<<release<<bar->value()<<changed<<"coastms"<<coastTimer.elapsed();
                check(changed>=2&&release!=origin,"diagnostic presented frames must move during drag");
                check(distinct>=2&&lastCoastOffset!=coastOrigin&&bar->value()!=release,"two successive presented content changes must follow the first post-release observation");
                sc->stop();wait(80);
            }
            check(!v->findChild<QOpenGLWidget*>(),"masked diagnostic viewport must not switch from native backing to a GL child on drag");
        };
        sweep(list);list->verticalScrollBar()->setValue(0);wait(100);
        auto p=list->visualItemRect(list->item(0)).center();
        sendTouch(list->viewport(),QEvent::TouchBegin,p);sendTouch(list->viewport(),QEvent::TouchEnd,p);
        checkEventually([&]{return doc->isVisible()&&doc->document()->blockCount()>=500;},"open long report by touch");
        sweep(doc);
        // Refresh through the real Back button while repeated input arrives;
        // do not overwrite or delete any reports. These only use fixture files.
        for(int cycle=0;cycle<3;++cycle){
            bool back=false;
            for(auto *b:history->findChildren<QPushButton*>())if(b->isVisible()&&b->text()=="返回列表"){b->click();back=true;break;}
            check(back,"return from report");
            auto pt=list->viewport()->rect().center();
            sendTouch(list->viewport(),QEvent::TouchBegin,pt);
            sendTouch(list->viewport(),QEvent::TouchUpdate,pt-QPoint(0,60));
            sendTouch(list->viewport(),QEvent::TouchEnd,pt-QPoint(0,60));
            checkEventually([&]{return list->isEnabled()&&list->count()==64;},"refresh completes after interrupted gesture");
            QScroller::scroller(list->viewport())->stop();list->verticalScrollBar()->setValue(0);wait(35);
            p=list->visualItemRect(list->item(cycle)).center();
            sendTouch(list->viewport(),QEvent::TouchBegin,p);sendTouch(list->viewport(),QEvent::TouchEnd,p);
            checkEventually([&]{return doc->isVisible()&&doc->document()->blockCount()>=500;},"next refreshed report opens");
        }
        history->reject();wait(120);
        qInfo()<<"diagnostic-motion PASS"<<(light?"light":"dark");
    }
    delete root;return 0;
}
