// Included inside AlbumShare: one manager shared by Settings and Album.
// Dialog-owned async requests cannot deliver into another screen or session.
private:
    QJsonArray remoteProtocolMetadata;
    static bool remoteLightTheme(const QWidget *owner){
        const auto setting=owner->window()->property("lightTheme");
        return setting.isValid()?setting.toBool():owner->palette().color(QPalette::Window).lightness()>170;
    }
    class RemoteDialog : public TouchSettings::CardDialog {
    public:
        RemoteDialog(QWidget *parent,const QString &title)
            :CardDialog(parent,title,1428,false){
            auto *outer=static_cast<QVBoxLayout*>(layout());
            outer->setSpacing(0);outer->setContentsMargins(18,12,18,16);
            const bool compact=parent->height()<850;
            body->setSpacing(compact?10:16);
            body->setContentsMargins(compact?20:26,compact?12:24,compact?20:26,compact?6:14);
            setAttribute(Qt::WA_StyledBackground);
        }
        void showEvent(QShowEvent *event)override {
            CardDialog::showEvent(event);setMaximumHeight(sizeHint().height());
        }
        QSize sizeHint()const override{
            const auto available=parentWidget()->size();
            return {qMin(1428,qMax(280,available.width()-40)),qMin(968,qMax(280,available.height()-44))};
        }
    };
    class RemoteEditorDialog final : public RemoteDialog {
        QPointer<QWidget> panel,footer,dock;
        bool lightTheme=false;
        bool keyboardOpen=false;
        QRect visibleCard;
        void layoutEditor(){
            if(!isVisible()||!panel||!footer||!dock)return;
            const QSize area=parentWidget()->size();
            // Keep the opaque native shell at one size. Move the form and
            // dock straight to their final positions in the same event turn:
            // repeated X11 shape changes stalled on the board.
            const QSize shell(area.width()-16,area.height()-24);
            if(size()!=shell)setFixedSize(shell);
            const QPoint origin=parentWidget()->mapToGlobal(QPoint(8,12))+sheetOffset();
            if(pos()!=origin)move(origin);
            const int pw=qMin(1640,area.width()*17/20), px=(width()-pw)/2;
            const int closedHeight=qMin(780,area.height()-100)-24;
            const int closedTop=(height()-closedHeight)/2;
            const int keyHeight=qBound(1,dock->sizeHint().height(),qMax(1,height()-220));
            const int dockTop=height()-12-keyHeight;
            const int top=keyboardOpen?12:closedTop;
            const int bottom=keyboardOpen?dockTop-8:closedTop+closedHeight;
            const int cardHeight=bottom-top;
            const int fh=qBound(1,footer->sizeHint().height(),qMax(1,cardHeight-1));
            panel->setGeometry(px,top,pw,cardHeight-fh);
            footer->setGeometry(px,bottom-fh,pw,fh);
            dock->setGeometry(0,keyboardOpen?dockTop:height(),width(),keyHeight);
            const QRect card(px,top,pw,cardHeight);
            QRegion exposed=TouchSettings::roundedRegion(card,28);
            if(keyboardOpen)
                exposed+=TouchSettings::roundedRegion(dock->geometry(),22).intersected(rect());
            const QRegion previous=mask();
            if(previous==exposed&&visibleCard==card)return;
            visibleCard=card;
            if(previous!=exposed)setMask(exposed);
            update(exposed);
        }
    public:
        RemoteEditorDialog(QWidget *owner,const QString &title):RemoteDialog(owner,title){
            setObjectName("remoteEditorWindow");
            // This is a real opaque X11 window. An ARGB top-level requires a
            // compositor and can otherwise present a black modal on the board.
            // The native window mask, not pixel alpha, exposes the owner.
            setAttribute(Qt::WA_OpaquePaintEvent);
        }
        void configureDock(TouchSettings::TouchKeyboardDock *dockWidget){
            auto *box=static_cast<QVBoxLayout*>(layout());
            panel=body->parentWidget();dock=dockWidget;
            // The fixed action row precedes the keyboard. Keep it card-width
            // in both modes and let the keyboard alone use the wider surface.
            footer=box->itemAt(1)->widget();
            panel->setObjectName("remoteEditorPanel");footer->setObjectName("remoteEditorFooter");
            panel->setAttribute(Qt::WA_StyledBackground);footer->setAttribute(Qt::WA_StyledBackground);
            box->removeWidget(panel);box->removeWidget(footer);box->removeWidget(dock);
            box->setSizeConstraint(QLayout::SetNoConstraint);
            dockWidget->setVisibilityDriver([this](bool open){
                if(keyboardOpen==open)return;
                keyboardOpen=open;layoutEditor();
                // A short native position cue follows the layout change. The
                // shape and viewport are fixed while this motion settles.
                settleSheetFrom(open?14:-14,TouchMotion::duration(90,65));
            });
            dock->installEventFilter(this);parentWidget()->installEventFilter(this);
            lightTheme=remoteLightTheme(parentWidget());
            setStyleSheet(styleSheet()+"QDialog#remoteEditorWindow{border:0;}");
        }
    protected:
        void paintEvent(QPaintEvent *)override{
            if(!panel||!footer)return;
            QPainter p(this);p.fillRect(rect(),QColor(lightTheme?"#f9fbfe":"#22272f"));
            p.setRenderHint(QPainter::Antialiasing);
            p.setBrush(QColor(lightTheme?"#f9fbfe":"#22272f"));
            p.setPen(QColor(lightTheme?"#c9d6e6":"#435161"));
            p.drawRoundedRect(QRectF(visibleCard).adjusted(.5,.5,-.5,-.5),28,28);
        }
        void showEvent(QShowEvent *e)override{
            QDialog::showEvent(e);layoutEditor();enterSheet();
        }
        void resizeEvent(QResizeEvent *e)override{QDialog::resizeEvent(e);}
        bool eventFilter(QObject *target,QEvent *event)override{
            if((target==parentWidget()&&event->type()==QEvent::Resize)||
               (target==dock&&event->type()==QEvent::LayoutRequest))
                QTimer::singleShot(0,this,[this]{layoutEditor();});
            return RemoteDialog::eventFilter(target,event);
        }
    };
    static void remoteHeader(RemoteDialog &d,QPushButton *back,const QString &caption={}){
        auto *heading=d.findChild<QLabel*>("cardHeading");
        auto *header=new QHBoxLayout;header->setSpacing(18);
        if(back){
            back->setText("‹");back->setAccessibleName("返回");back->setObjectName("remoteBack");
            back->setFixedSize(72,d.parentWidget()->height()<850?58:72);
            header->addWidget(back);
        }
        d.body->removeWidget(heading);header->addWidget(heading,1);
        d.body->insertLayout(0,header);
        if(!caption.isEmpty()){auto *label=remoteLabel(caption);label->setObjectName("remoteCaption");d.body->insertWidget(1,label);}
    }
    static void remoteCard(QDialog &d,const char *id){
        d.setProperty("albumDialog",true);d.setProperty("remotePage",id);

        const bool light=remoteLightTheme(d.parentWidget());
        const bool compact=d.parentWidget()->height()<850;
        d.setStyleSheet(d.styleSheet()+QStringLiteral(
            "QDialog[remotePage]{background:%1;border:1px solid %2;border-radius:32px;}"
            "QDialog[remotePage=servers],QDialog[remotePage=manage]{border:0;}"
            "QDialog[remotePage] QWidget#dialogCard{background:transparent;border:0;}"
            "QDialog[remotePage] QLabel#remoteCaption{color:%10;font-size:27px;}"
            "QDialog[remotePage] QLabel{color:%3;font-size:%4px;}"
            "QDialog[remotePage] QLabel#cardHeading{font-size:%5px;font-weight:650;}"
            "QDialog[remotePage] QLabel#remoteItemTitle{font-weight:650;}"
            "QDialog[remotePage] QLabel#remoteItemSubtitle{font-size:25px;}"
            "QDialog[remotePage] QLabel#remoteItemStatus{font-size:26px;font-weight:650;}"
            "QDialog[remotePage] QLabel#remotePath{background:%6;color:%7;padding:10px 18px;border-radius:18px;}"
            "QDialog[remotePage] QFrame#remoteGroup{background:%8;border:1px solid %2;border-radius:24px;}"
            "QDialog[remotePage] QListWidget{background:%1;color:%3;border:0;}"
            "QDialog[remotePage] QFrame#remoteRow{background:%8;border:1px solid %2;border-radius:24px;}"
            "QDialog[remotePage] QFrame#remoteRow[chosen=true]{background:%6;border:2px solid %7;}"
            "QDialog[remotePage] QListWidget::item{padding:8px 14px;}"
            "QDialog[remotePage] QListWidget#remoteServers{outline:0;}"
            "QDialog[remotePage] QListWidget#remoteServers::item,QDialog[remotePage] QListWidget#remoteServers::item:hover,QDialog[remotePage] QListWidget#remoteServers::item:focus, QDialog[remotePage] QListWidget#remoteServers::item:selected{background:transparent;border:0;}"
            "QDialog[remotePage] QPushButton{background:%8;color:%3;border:1px solid %2;border-radius:18px;font-size:%4px;}"
            "QDialog[remotePage] QPushButton:disabled{color:%10;}"
            "QDialog[remotePage] QLineEdit{background:%1;color:%3;border:1px solid %2;border-radius:16px;padding:0 12px;font-size:%4px;}"
            "QDialog[remotePage] QLineEdit:focus{border:2px solid %9;}"
            "QDialog[remotePage] QScrollArea,QDialog[remotePage] QScrollArea>QWidget>QWidget{background:%1;border:0;}"
            "QDialog[remotePage] #touchKeyboardDock{background:%8;border:1px solid %2;border-radius:24px;}"
            "QDialog[remotePage] #touchKeyboardDock QPushButton{background:%1;font-size:24px;border-radius:12px;}"
            "QDialog[remotePage] QPushButton[dialogPrimary=true]:enabled{background:%9;color:white;border-radius:24px;}"
            ).arg(light?"#f9fbfe":"#22272f",light?"#c9d6e6":"#435161",light?"#18212b":"#f2f4f6",
                  compact?"25":"32",compact?"38":"48",light?"#e7f1ff":"#203954",
                  light?"#074f9e":"#82c2ff",light?"#edf2f7":"#303a47",light?"#0865c4":"#0868cf").arg(light?"#667587":"#aab6c6"));
    }
    static QLabel *remoteLabel(const QString &text={}){
        auto *l=new QLabel(text);l->setTextFormat(Qt::PlainText);l->setWordWrap(true);
        return l;
    }
    static QPushButton *remoteButton(QHBoxLayout *bar,const QString &title,const char *id,bool primary=false){
        auto *b=control(title);b->setObjectName(id);
        if(primary)b->setProperty("dialogPrimary",true);
        bar->addWidget(b,1);return b;
    }
    template<class List=SettingsList>
    static List *remoteList(QDialog &d){
        auto *list=new List(&d);
        list->setVerticalScrollMode(QAbstractItemView::ScrollPerPixel);
        list->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
        list->setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
        list->setTextElideMode(Qt::ElideMiddle);list->setIconSize(QSize(30,30));
        list->setMinimumHeight(126);list->setSpacing(d.parentWidget()->height()<850?6:9);
        list->setAccessibleName("列表");list->setWordWrap(false);
        if constexpr(std::is_same<List,SettingsList>::value)QScroller::grabGesture(list->viewport(),QScroller::TouchGesture);
        return list;
    }
    static QIcon remoteLamp(const QColor &color){
        QPixmap pix(32,32);pix.fill(Qt::transparent);
        QPainter p(&pix);p.setRenderHint(QPainter::Antialiasing);p.setPen(Qt::NoPen);
        p.setBrush(color);p.drawEllipse(QRectF(5,5,22,22));return QIcon(pix);
    }
    static QString protocolTitle(const QString &p){
        if(p=="webdav")return "WebDAV (HTTPS)";
        if(p=="smb")return "SMB";
        if(p=="ftp")return "FTP（未加密）";
        return p.toUpper();
    }
    static int protocolPort(const QString &p){
        return p=="sftp"?22:p=="smb"?445:p=="webdav"?443:21;
    }
    bool editRemote(const QJsonObject &profile,QJsonArray protocols,QString *savedId=nullptr){
        using namespace TouchSettings;
        if(protocols.isEmpty())protocols=remoteProtocolMetadata;
        RemoteEditorDialog d(owner,profile.isEmpty()?"添加远程存储":"编辑远程存储");
        remoteCard(d,"editor");
        auto *scroll=new SettingsScroll;scroll->enableScrollPosition();
        auto *inside=new QWidget;auto *form=new QVBoxLayout(inside);scroll->setWidget(inside);
        form->setContentsMargins(8,4,8,8);form->setSpacing(12);
        scroll->setMinimumHeight(110);d.body->addWidget(scroll,1);
        QString protocol=profile["protocol"].toString("sftp");
        auto *protocolButton=control("");protocolButton->setObjectName("remoteProtocol");
        TouchSettings::sizeAction(protocolButton,owner->height()<850?60:84);
        auto group=[&]{
            auto *card=new QFrame;card->setObjectName("remoteGroup");form->addWidget(card);
            auto *grid=new QGridLayout(card);grid->setContentsMargins(18,14,18,14);
            grid->setSpacing(12);grid->setColumnStretch(0,1);grid->setColumnStretch(1,1);return grid;
        };
        auto *basic=group();
        basic->addWidget(protocolButton,0,1);
        QList<QLineEdit*> inputs;
        QList<QPair<QPushButton*,QLineEdit*>> fieldLabels;
        auto field=[&](const QString &title,const char *key,QGridLayout *grid,int y,int x,int span=1){
            auto *edit=new QLineEdit(profile.value(key).toString());edit->setObjectName(key);
            edit->setAccessibleName(title);edit->setContextMenuPolicy(Qt::NoContextMenu);
            auto *box=new QWidget;auto *stack=new QVBoxLayout(box);stack->setContentsMargins(0,0,0,0);
            stack->setSpacing(0);
            auto *label=new TouchAction(title,box);
            label->setObjectName(QStringLiteral("remoteFieldLabel_")+QString::fromLatin1(key));
            label->setFocusPolicy(Qt::NoFocus);label->setAutoDefault(false);
            label->setMinimumHeight(owner->height()<850?32:38);
            label->setStyleSheet("QPushButton{border:none;background:transparent;text-align:left;padding:0 8px;}");
            stack->addWidget(label);stack->addWidget(edit);
            const int fieldHeight=owner->height()<850?72:96;
            edit->setMinimumHeight(fieldHeight);
            // Qt's inherited TouchShell stylesheet otherwise replaces the
            // widget minimum with its generic 40 px QLineEdit content height.
            edit->setStyleSheet(QStringLiteral("QLineEdit{min-height:%1px;}").arg(fieldHeight-2));
            grid->addWidget(box,y,x,1,span);inputs<<edit;fieldLabels.append(qMakePair(static_cast<QPushButton*>(label),edit));return edit;
        };
        auto *name=field("名称 *","name",basic,0,0),*host=field("主机地址 *","host",basic,1,0);
        const auto existingName=profile["name"].toString();
        const auto nameRx=QRegularExpression(QStringLiteral("[\\x20-\\x7e]{0,80}")+
            (existingName.isEmpty()?QString():QString("|")+QRegularExpression::escape(existingName)));
        name->setValidator(new QRegularExpressionValidator(nameRx,name));
        name->setAttribute(Qt::WA_InputMethodEnabled,false);
        name->setPlaceholderText("英文、数字、半角符号");
        auto *port=field("端口（选填）","port",basic,1,1);
        auto *directory=field("挂载目录","directory",basic,2,0,2);
        auto *user=field("用户名（选填）","user",basic,3,0),*pass=field("密码（选填）","password",basic,3,1);
        auto *directoryLabel=directory->parentWidget()->findChild<QPushButton*>("remoteFieldLabel_directory");
        auto splitSmb=[](const QString &value,QString *share,QString *subdir){
            if(value.isEmpty()||value=="/"){
                if(share)share->clear();
                if(subdir)*subdir="/";
                return true;
            }
            QString path=value;
            if(path.startsWith('/'))path.remove(0,1);
            if(path.endsWith('/'))path.chop(1);
            auto parts=path.split('/');
            if(parts.isEmpty() || parts.first().trimmed().isEmpty())return false;
            const QString invalid=QStringLiteral(":*?\"<>|");
            for(const QChar c:parts.first())if(invalid.contains(c))return false;
            for(const QString &part:parts){
                if(part.isEmpty()||part.size()>255||part=="."||part==".."||part.contains(QChar(92)))return false;
                for(QChar c:part)if(c.unicode()<32||c.unicode()==127)return false;
            }
            if(share)*share=parts.first();
            parts.removeFirst();
            if(parts.join('/').size()>2047)return false;
            if(subdir)*subdir="/"+parts.join('/');
            return true;
        };
        QString smbDraft="/",otherDraft=profile["directory"].toString("/");
        if(protocol=="smb"&&!profile["share"].toString().isEmpty()){
            smbDraft="/"+profile["share"].toString();
            if(otherDraft!="/"&&!otherDraft.isEmpty())smbDraft+=(otherDraft.startsWith('/')?"":"/")+otherDraft;
            otherDraft="/";
        }
        port->setValidator(new QIntValidator(1,65535,port));
        port->setText(QString::number(profile["port"].toInt(protocolPort(protocol))));
        directory->setText(protocol=="smb"?smbDraft:otherDraft);
        pass->setEchoMode(QLineEdit::Password);
        if(!profile.isEmpty())pass->setPlaceholderText("留空保留原密码");
        auto *pin=field("主机指纹（选填）","host_key",basic,4,0,2);pin->setPlaceholderText("SHA256:…");
        auto *state=remoteLabel();form->addWidget(state);
        port->setProperty("touchKeyboardMode","numeric");
        // Two landscape bands keep the main display clear even with the keyboard open.
        // Smaller screens retain focus-aware scrolling instead of shrinking tap targets.
        const bool wide=owner->width()>=1500;
        const int columns=wide?4:3;
        for(int c=0;c<columns;++c)basic->setColumnStretch(c,1);
        auto place=[&](QWidget *w,int cell,int span=1){
            basic->removeWidget(w);
            basic->addWidget(w,cell/columns,cell%columns,1,span);
        };
        auto *protocolBox=new QWidget;
        auto *protocolStack=new QVBoxLayout(protocolBox);protocolStack->setContentsMargins(0,0,0,0);protocolStack->setSpacing(0);
        auto *protocolLabel=new TouchAction("协议 *",protocolBox);
        protocolLabel->setFocusPolicy(Qt::NoFocus);protocolLabel->setAutoDefault(false);
        protocolLabel->setMinimumHeight(owner->height()<850?32:38);
        protocolLabel->setStyleSheet("QPushButton{border:none;background:transparent;text-align:left;padding:0 8px;}");
        protocolStack->addWidget(protocolLabel);protocolStack->addWidget(protocolButton);
        TouchSettings::sizeAction(protocolButton,owner->height()<850?72:96);
        connect(protocolLabel,&QPushButton::clicked,protocolButton,&QPushButton::click);
        place(name->parentWidget(),0);place(protocolBox,1);
        place(host->parentWidget(),2);place(port->parentWidget(),3);
        place(directory->parentWidget(),4);place(user->parentWidget(),5);
        place(pass->parentWidget(),6);place(pin->parentWidget(),7,wide?1:2);
        auto *bar=new QHBoxLayout;d.pinActions(bar);
        auto *keys=dockKeyboard(&d,static_cast<QVBoxLayout*>(d.layout()),scroll,inputs);
        d.configureDock(keys);
        for(const auto &entry:fieldLabels)
            connect(entry.first,&QPushButton::clicked,keys,[keys,edit=entry.second]{keys->openFor(edit);});
        auto *back=control("返回");remoteHeader(d,back);
        auto *save=remoteButton(bar,"保存","remoteSave",true);
        back->setFocus(Qt::OtherFocusReason);
        connect(back,&QPushButton::clicked,&d,&QDialog::reject);
        auto protocolAvailable=[&](const QString &id){for(const auto &entry:protocols){
            const auto o=entry.toObject();if(o["id"].toString()==id)return o["supported"].toBool();
        }return false;};
        if(profile.isEmpty()&&!protocolAvailable(protocol))for(auto v:protocols){auto o=v.toObject();
            if(o["supported"].toBool()){protocol=o["id"].toString();port->setText(QString::number(protocolPort(protocol)));break;}}
        auto update=[&]{
            protocolButton->setText(protocols.isEmpty()?"正在读取协议…":protocolTitle(protocol)+"  ›");
            protocolButton->setEnabled(profile.isEmpty()&&!protocols.isEmpty());
            protocolLabel->setEnabled(protocolButton->isEnabled());
            protocolButton->setAccessibleName("协议："+protocolTitle(protocol));
            const QString title="挂载目录（选填）";
            directoryLabel->setText(title);directory->setAccessibleName(title);
            directory->setPlaceholderText("/");
            port->setPlaceholderText(QString::number(protocolPort(protocol)));
            pin->parentWidget()->setVisible(protocol=="sftp");
            const auto typed=name->text();
            const bool ascii=std::all_of(typed.cbegin(),typed.cend(),[](QChar c){return c.unicode()>=32&&c.unicode()<=126;});
            const bool unchanged=!profile.isEmpty()&&typed==profile["name"].toString();
            save->setEnabled((unchanged||(ascii&&typed.size()<=80))&&protocolAvailable(protocol)&&!typed.trimmed().isEmpty()&&
                !host->text().trimmed().isEmpty()&&(port->text().isEmpty()||port->hasAcceptableInput())&&
                (protocol!="smb"||splitSmb(directory->text(),nullptr,nullptr)));
        };
        protocolButton->setEnabled(profile.isEmpty());
        connect(protocolButton,&QPushButton::clicked,&d,[&]{
            keys->dismiss();
            CardDialog picker(&d,"选择协议",760,false);remoteCard(picker,"protocol");
            picker.setProperty("lightTheme",remoteLightTheme(owner));
            // The wheel changes a local draft only; cancelling must not reset
            // the user's custom port or discard protocol-specific inputs.
            auto *choices=new QComboBox(&picker);choices->setObjectName("remoteProtocolChoices");choices->hide();
            for(const auto &v:protocols){
                const auto o=v.toObject();const auto id=o["id"].toString();
                const bool ok=o["supported"].toBool();
                choices->addItem(protocolTitle(id)+(ok?"":" · 本机不支持"),id);
                if(!ok)static_cast<QStandardItemModel*>(choices->model())->item(choices->count()-1)->setEnabled(false);
            }
            choices->setCurrentIndex(choices->findData(protocol));
            auto *wheel=new OptionWheel("协议",choices,nullptr,owner->height()<850?64:74);
            wheel->setObjectName("remoteProtocolWheel");picker.body->addWidget(wheel);
            auto *bar=new QHBoxLayout;picker.body->addLayout(bar);
            auto *cancel=remoteButton(bar,"取消","remoteProtocolCancel");
            auto *apply=remoteButton(bar,"确定","remoteProtocolApply",true);
            auto currentValid=[&]{return protocolAvailable(choices->currentData().toString());};
            apply->setEnabled(currentValid());
            connect(choices,QOverload<int>::of(&QComboBox::currentIndexChanged),&picker,[&]{apply->setEnabled(currentValid());});
            connect(cancel,&QPushButton::clicked,&picker,&QDialog::reject);
            bool committed=false;
            connect(apply,&QPushButton::clicked,&picker,[&]{
                if(committed||picker.property("sheetLeaving").toBool()||!currentValid())return;
                const auto id=choices->currentData().toString();
                committed=true;
                if(protocol!=id){
                    if(protocol=="smb")smbDraft=directory->text();else otherDraft=directory->text();
                    protocol=id;directory->setText(id=="smb"?smbDraft:otherDraft);
                    port->setText(QString::number(protocolPort(id)));
                }
                // Commit the exact choice before restoring focus to the editor.
                update();picker.accept();
            });
            wheel->setFocus(Qt::OtherFocusReason);
            picker.exec();
            update();
            d.activateWindow();
            protocolButton->setFocus(Qt::OtherFocusReason);
        });
        for(auto *edit:inputs)connect(edit,&QLineEdit::textChanged,&d,update);
        connect(save,&QPushButton::clicked,&d,[&]{
            QJsonObject data{{"name",name->text()==existingName?existingName:name->text().trimmed()},{"host",host->text().trimmed()},
                {"protocol",protocol},{"port",port->text().isEmpty()?protocolPort(protocol):port->text().toInt()},{"directory",directory->text().isEmpty()?QStringLiteral("/"):directory->text()},
                {"user",user->text()}};
            if(!profile.isEmpty())data["id"]=profile["id"];
            // Retain the old secret only for the same authentication endpoint.
            const bool sameIdentity=!profile.isEmpty() &&
                profile["host"].toString().trimmed().compare(data["host"].toString(),Qt::CaseInsensitive)==0 &&
                profile["port"].toInt(protocolPort(protocol))==data["port"].toInt() && profile["user"].toString()==user->text();
            if(!sameIdentity||!pass->text().isEmpty())data["password"]=pass->text();
            if(protocol=="smb"){
                QString share,subdir;if(!splitSmb(directory->text(),&share,&subdir))return;
                data["share"]=share;data["directory"]=subdir;
            }
            if(protocol=="sftp")data["host_key"]=pin->text().trimmed();
            keys->dismiss();save->setEnabled(false);inside->setEnabled(false);back->setEnabled(false);
            request(&d,"remote-save",data,[&](QJsonObject r){
                if(!r.contains("error")){if(savedId)*savedId=r["saved_id"].toString();d.accept();return;}
                inside->setEnabled(true);back->setEnabled(true);update();state->setText(r["error"].toString());scroll->ensureWidgetVisible(state);
            });
        });
        update();
        if(protocols.isEmpty())request(&d,"remote-list",{},[&](QJsonObject r){
            protocols=r["protocols"].toArray();
            if(!protocols.isEmpty())remoteProtocolMetadata=protocols;
            if(protocols.isEmpty())state->setText(r["error"].toString("无法读取本机协议，请关闭后重试。"));
            else if(!protocolAvailable(protocol))for(auto v:protocols){const auto o=v.toObject();
                if(o["supported"].toBool()){
                    protocol=o["id"].toString();port->setText(QString::number(protocolPort(protocol)));break;
                }}
            update();
        });
        return d.exec()==QDialog::Accepted;
    }
    class FolderPathLabel final : public QLabel {
        QString fullPath;
        void refreshText(){setText(fontMetrics().elidedText(fullPath,Qt::ElideMiddle,qMax(1,contentsRect().width()-38)));}
    public:
        FolderPathLabel(){setTextFormat(Qt::PlainText);setSizePolicy(QSizePolicy::Ignored,QSizePolicy::Preferred);}
        void setPath(const QString &p){fullPath=p;setAccessibleName(p);setToolTip(p);refreshText();}
    protected:
        void resizeEvent(QResizeEvent *event)override{QLabel::resizeEvent(event);refreshText();}
    };
    class RemoteFolderList final : public QListWidget {
        class FolderRow final : public QStyledItemDelegate {
            bool light;
        public:
            FolderRow(QObject *owner,bool value):QStyledItemDelegate(owner),light(value){}
            void paint(QPainter *p,const QStyleOptionViewItem &option,const QModelIndex &index)const override{
                if(!option.rect.isValid())return;
                const bool selected=option.state.testFlag(QStyle::State_Selected);
                const auto fg=QColor(selected?(light?"#074f9e":"#b5daff"):(light?"#18212b":"#f2f4f6"));
                p->save();p->setRenderHint(QPainter::Antialiasing);
                if(selected){
                    p->setPen(QPen(QColor(light?"#0865c4":"#82c2ff"),2));
                    p->setBrush(QColor(light?"#e7f1ff":"#203954"));
                    p->drawRoundedRect(QRectF(option.rect).adjusted(5,2,-5,-2),16,16);
                }
                // Use a device-independent outline instead of the native theme's
                // selected-icon pixmap (which may carry a square backdrop).
                const int x=option.rect.left()+21,y=option.rect.center().y()-12;
                QPainterPath folder;
                folder.moveTo(x,y+5);folder.lineTo(x,y);folder.lineTo(x+10,y);
                folder.lineTo(x+14,y+5);folder.lineTo(x+31,y+5);folder.lineTo(x+31,y+23);
                folder.lineTo(x,y+23);folder.closeSubpath();
                p->setPen(QPen(fg,2,Qt::SolidLine,Qt::RoundCap,Qt::RoundJoin));p->setBrush(Qt::NoBrush);p->drawPath(folder);
                const QRect label=option.rect.adjusted(69,0,-19,0);
                p->setPen(fg);p->setFont(option.font);
                p->drawText(label,Qt::AlignVCenter|Qt::AlignLeft|Qt::TextSingleLine,
                    option.fontMetrics.elidedText(index.data(Qt::DisplayRole).toString(),Qt::ElideMiddle,qMax(0,label.width())));
                p->restore();
            }
        };
        QColor surface;
        QElapsedTimer clock;
        QPersistentModelIndex down,last;
        QPointF start,lastPos;
        qint64 lastAt=0;
        bool tracking=false,moved=false,touch=false;
        int finger=-1;
        void clearTap(){last=QPersistentModelIndex();}
        void begin(QPointF pos,bool kinetic){
            auto *scroll=QScroller::scroller(viewport());
            const bool stopping=scroll->state()==QScroller::Scrolling;
            if(!kinetic&&stopping)scroll->stop();
            tracking=true;moved=stopping;start=pos;down=indexAt(pos.toPoint());
            if(stopping)clearTap();
            if(kinetic)scroll->handleInput(QScroller::InputPress,pos,clock.elapsed());
        }
        void movePoint(QPointF pos,bool kinetic){
            if(!tracking)return;
            if((pos-start).manhattanLength()>12){moved=true;clearTap();}
            if(kinetic)QScroller::scroller(viewport())->handleInput(QScroller::InputMove,pos,clock.elapsed());
        }
        void end(QPointF pos,bool kinetic){
            if(!tracking)return;
            if((pos-start).manhattanLength()>12)moved=true;
            if(kinetic){
                auto *scroll=QScroller::scroller(viewport());
                moved=moved||scroll->state()==QScroller::Dragging||scroll->state()==QScroller::Scrolling;
                scroll->handleInput(QScroller::InputRelease,pos,clock.elapsed());
            }
            tracking=false;
            const auto index=indexAt(pos.toPoint());
            if(moved||!index.isValid()||index!=down){clearTap();return;}
            auto *row=item(index.row());
            if(!row||!(row->flags()&Qt::ItemIsEnabled)){clearTap();return;}
            const qint64 at=clock.elapsed();
            if(last==index&&at-lastAt<=QApplication::doubleClickInterval()&&(pos-lastPos).manhattanLength()<=24){
                clearTap();emit itemActivated(row);
            }else{
                last=index;lastAt=at;lastPos=pos;
                setCurrentItem(row);setFocus(Qt::OtherFocusReason);emit itemClicked(row);
            }
        }
    public:
        explicit RemoteFolderList(QWidget *parent):QListWidget(parent){
            const bool light=remoteLightTheme(parent->parentWidget());
            surface=QColor(light?"#f9fbfe":"#22272f");
            clock.start();viewport()->setAttribute(Qt::WA_AcceptTouchEvents);
            viewport()->setAttribute(Qt::WA_OpaquePaintEvent);
            setFrameStyle(QFrame::NoFrame);
            QFont textFont=font();textFont.setPixelSize(parent->parentWidget()->height()<850?25:31);setFont(textFont);
            setItemDelegate(new FolderRow(this,light));
        }
    protected:
        void paintEvent(QPaintEvent *event)override{
            {QPainter p(viewport());p.fillRect(event->rect(),surface);}
            QListWidget::paintEvent(event);
        }
        void scrollContentsBy(int dx,int dy)override{
            QListWidget::scrollContentsBy(dx,dy);
            // Repaint the stable opaque viewport instead of leaving the old
            // cached GPU rows mapped above newly scrolled contents.
            viewport()->update();
        }
        bool viewportEvent(QEvent *event)override{
            switch(event->type()){
            case QEvent::TouchBegin:case QEvent::TouchUpdate:case QEvent::TouchEnd:{
                auto *e=static_cast<QTouchEvent*>(event);
#if QT_VERSION >= QT_VERSION_CHECK(6,0,0)
                const auto points=e->points();
                const auto pointPos=[this](const QEventPoint &point){return QPointF(viewport()->mapFromGlobal(point.globalPosition().toPoint()));};
#else
                const auto points=e->touchPoints();
                const auto pointPos=[this](const QTouchEvent::TouchPoint &point){return QPointF(viewport()->mapFromGlobal(point.screenPos().toPoint()));};
#endif
                if(event->type()==QEvent::TouchBegin){
                    touch=true;
                    if(points.size()==1){finger=points.first().id();begin(pointPos(points.first()),true);}
                    else finger=-1;
                }else{
                    if(points.size()!=1){QScroller::scroller(viewport())->stop();tracking=false;clearTap();}
                    else if(points.first().id()==finger){
                        if(event->type()==QEvent::TouchEnd)end(pointPos(points.first()),true);
                        else movePoint(pointPos(points.first()),true);
                    }
                    if(event->type()==QEvent::TouchEnd){touch=false;tracking=false;finger=-1;}
                }
                event->accept();return true;}
            case QEvent::TouchCancel:
                QScroller::scroller(viewport())->stop();touch=false;tracking=false;clearTap();return true;
            default:return QListWidget::viewportEvent(event);
            }
        }
        void mousePressEvent(QMouseEvent *e)override{
            if(e->button()!=Qt::LeftButton||touch){e->ignore();return;}
            begin(e->pos(),true);e->accept();
        }
        void mouseMoveEvent(QMouseEvent *e)override{if(!touch)movePoint(e->pos(),true);e->accept();}
        void mouseReleaseEvent(QMouseEvent *e)override{if(!touch&&e->button()==Qt::LeftButton)end(e->pos(),true);e->accept();}
        void mouseDoubleClickEvent(QMouseEvent *e)override{mousePressEvent(e);}
        void wheelEvent(QWheelEvent *e)override{clearTap();QListWidget::wheelEvent(e);}
    };
#ifdef PHASEONE_REMOTE_FOLDER_FIXTURE
    friend struct RemoteFolderUiFixture;
#endif
    bool confirmRemoteCopies(QWidget *parent,const QJsonArray &rows){
        using namespace TouchSettings;
        const bool compact=owner->height()<850,light=lightTheme(owner);
        CardDialog prompt(parent,"发现同名文件",compact?960:1180,false);
        prompt.setProperty("remotePage","conflicts");
        prompt.setProperty("albumDialog",true);
        prompt.setStyleSheet(QString(
            "QWidget#dialogCard{background:%1;border:1px solid %2;border-radius:32px;}"
            "QLabel{color:%3;}QLabel#cardHeading{font-size:%4px;font-weight:650;}"
            "QLabel#conflictSummary,QLabel#conflictNote{font-size:%5px;}"
            "QListWidget#remoteConflictNames{background:%6;color:%3;border:1px solid %2;border-radius:19px;font-size:%7px;outline:0;padding:8px;}"
            "QListWidget#remoteConflictNames::item{padding:0 14px;}"
            "QPushButton#remoteConflictCopy,QPushButton#remoteConflictCancel{font-size:%8px;font-weight:650;border-radius:24px;border:2px solid %2;}"
            "QPushButton#remoteConflictCancel{background:%6;color:%3;}"
            "QPushButton#remoteConflictCancel:pressed{background:%9;}"
            "QPushButton#remoteConflictCopy{background:%10;color:white;border-color:transparent;}"
            "QPushButton#remoteConflictCopy:pressed{background:#0556ad;}"
            "QPushButton#remoteConflictCopy:focus,QPushButton#remoteConflictCancel:focus{border-color:%11;}")
            .arg(light?"#f9fbfe":"#22272f",light?"#c9d6e6":"#435161",light?"#18212b":"#f2f4f6")
            .arg(compact?40:48).arg(compact?27:32)
            .arg(light?"#edf2f7":"#303a47").arg(compact?24:28).arg(compact?31:34)
            .arg(light?"#dce7f2":"#3a4859",light?"#0865c4":"#0868cf",light?"#074f9e":"#82c2ff"));
        prompt.body->setContentsMargins(compact?32:44,compact?26:38,compact?32:44,compact?30:42);
        prompt.body->setSpacing(compact?14:20);
        auto *summary=new QLabel(QString("目标文件夹里已有 %1 个同名文件").arg(rows.size()));
        summary->setObjectName("conflictSummary");prompt.body->addWidget(summary);
        auto *names=remoteList(prompt);names->setObjectName("remoteConflictNames");names->setSpacing(0);
        names->setSizeAdjustPolicy(QAbstractScrollArea::AdjustIgnored);
        names->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
        names->setTextElideMode(Qt::ElideMiddle);
        names->setSelectionMode(QAbstractItemView::NoSelection);
        names->setFocusPolicy(Qt::NoFocus);
        const int rowHeight=compact?45:52;
        names->setFixedHeight(qMin(4,qMax(1,int(rows.size())))*rowHeight+20);
        for(const auto &v:rows){
            const auto name=v.toObject()["name"].toString();auto *i=new QListWidgetItem(name,names);
            i->setToolTip(name.toHtmlEscaped());i->setSizeHint(QSize(0,rowHeight));
        }
        prompt.body->addWidget(names);
        auto *note=new QLabel("创建副本会给新文件加上「副本1」等后缀。\n原文件不变。");
        note->setObjectName("conflictNote");note->setWordWrap(true);prompt.body->addWidget(note);
        auto *actions=new QHBoxLayout;actions->setSpacing(compact?14:20);prompt.body->addLayout(actions);
        auto *cancel=remoteButton(actions,"取消","remoteConflictCancel");
        auto *copy=remoteButton(actions,"创建副本","remoteConflictCopy",true);
        for(auto *button:{cancel,copy}){button->setMinimumHeight(compact?92:108);button->setAutoDefault(false);}
        cancel->setFocus();
        connect(cancel,&QPushButton::clicked,&prompt,&QDialog::reject);
        connect(copy,&QPushButton::clicked,&prompt,&QDialog::accept);
        return prompt.exec()==QDialog::Accepted;
    }
    bool pickRemoteFolder(const QJsonObject &server,QJsonObject &data,QString &shown){
        using namespace TouchSettings;
        RemoteDialog d(owner,"选择保存文件夹");remoteCard(d,"folders");
        const bool compact=owner->height()<850;
        auto *back=control("返回");remoteHeader(d,back);
        auto *path=new FolderPathLabel;path->setObjectName("remotePath");path->setWordWrap(false);d.body->addWidget(path);
        auto *columns=new QHBoxLayout;columns->setSpacing(compact?12:20);d.body->addLayout(columns,1);
        auto *places=new QFrame;places->setObjectName("remoteGroup");places->setMaximumWidth(compact?260:330);
        auto *side=new QVBoxLayout(places);side->setContentsMargins(12,12,12,12);side->addWidget(remoteLabel("位置"));
        auto *root=control(server["name"].toString());root->setObjectName("remoteRoot");side->addWidget(root);
        auto *up=control("上一级");up->setObjectName("remoteUp");side->addWidget(up);side->addStretch();
        columns->addWidget(places,1);
        auto *list=remoteList<RemoteFolderList>(d);list->setObjectName("remoteFolders");list->setAccessibleName("文件夹列表");
        columns->addWidget(list,4);
        auto *status=remoteLabel();d.body->addWidget(status);
        auto *bar=new QHBoxLayout;d.pinActions(bar);
        auto *refresh=remoteButton(bar,"刷新","remoteRefresh");
        auto *create=remoteButton(bar,"新建文件夹","remoteNewFolder");
        auto *open=remoteButton(bar,"打开","remoteOpenFolder");
        auto *ok=remoteButton(bar,"存到这里","remoteChooseFolder",true);
        connect(back,&QPushButton::clicked,&d,&QDialog::reject);
        QObject requestScope;
        QString current,attempt;int generation=0;QPointer<QProcess> activeBrowse,activeConflict;
        bool copyConflicts=false;
        auto scopedPath=[&](const QString &relative){QString base=server["directory"].toString("/");
            if(server["protocol"]=="smb"&&!server["share"].toString().isEmpty())
                base="/"+server["share"].toString()+(base.startsWith('/')?base:"/"+base);
            if(!base.endsWith('/'))base+='/';return relative.isEmpty()?base:base+relative;};
        bool ready=false;
        QString chosen;
        const auto clearChoice=[&]{chosen.clear();open->setEnabled(false);list->setCurrentRow(-1);list->clearSelection();};
        std::function<void(QString)> browse=[&](QString relative){
            attempt=relative;int token=++generation;
            if(activeBrowse&&activeBrowse->state()!=QProcess::NotRunning)activeBrowse->kill();
            if(activeConflict&&activeConflict->state()!=QProcess::NotRunning)activeConflict->kill();
            copyConflicts=false;
            path->setPath(server["name"].toString()+"  ›  "+scopedPath(relative));ok->setEnabled(false);
            ready=false;clearChoice();create->setEnabled(false);list->clear();refresh->setEnabled(false);status->setStyleSheet({});status->setText("正在读取文件夹…");
            up->setEnabled(!relative.isEmpty());root->setEnabled(!relative.isEmpty());
            activeBrowse=request(&requestScope,"remote-browse",{{"server",server["id"]},{"folder",relative}},[&,token,relative](QJsonObject r){
                if(generation!=token)return;
                refresh->setEnabled(true);
                if(r.contains("error")||!r["folders"].isArray()||r["folder"].toString()!=relative){
                    status->setStyleSheet("color:#d34f4f");status->setText("● 不可用："+r["error"].toString("目录响应无效"));return;}
                current=relative;
                for(const auto &item:r["folders"].toArray()){
                    const auto o=item.toObject();auto *entry=new QListWidgetItem(d.style()->standardIcon(QStyle::SP_DirIcon),o["name"].toString(),list);
                    entry->setData(Qt::UserRole,o["path"].toString());entry->setSizeHint(QSize(0,compact?70:90));}
                ready=true;
                const bool writableLocation=!r["namespace_root"].toBool();
                status->setText(!writableLocation?"请选择共享并点「打开」。":list->count()?"轻点选择，双击打开；也可存到当前位置。":"此目录没有子文件夹，可以存到这里。");
                create->setEnabled(writableLocation);
                ok->setEnabled(writableLocation);
            });
        };
        connect(up,&QPushButton::clicked,&d,[&]{int n=attempt.lastIndexOf('/');browse(n<0?QString():attempt.left(n));});
        connect(refresh,&QPushButton::clicked,&d,[&]{browse(attempt);});
        connect(root,&QPushButton::clicked,&d,[&]{browse("");});
        // Selection and navigation are independent: a synthesized release at the end
        // of a drag can never open a directory or change the save destination.
        connect(list,&QListWidget::itemClicked,&d,[&](QListWidgetItem *item){
            if(!ready||list->verticalScrollBar()->isSliderDown()||
               QScroller::scroller(list->viewport())->state()==QScroller::Scrolling)return;
            chosen=item->data(Qt::UserRole).toString();open->setEnabled(!chosen.isEmpty());
        });
        connect(list,&QListWidget::currentItemChanged,&d,[&](QListWidgetItem *item){
            if(!ready)return;
            chosen=item?item->data(Qt::UserRole).toString():QString();
            open->setEnabled(!chosen.isEmpty());
        });
        connect(list,&QListWidget::itemActivated,&d,[&](QListWidgetItem *item){
            if(!ready||!item)return;
            const auto next=item->data(Qt::UserRole).toString();if(!next.isEmpty())browse(next);
        });
        connect(open,&QPushButton::clicked,&d,[&]{if(!chosen.isEmpty())browse(QString(chosen));});
        connect(create,&QPushButton::clicked,&d,[&]{
            if(!ready||!create->isEnabled())return;
            QString created;RemoteDialog form(&d,"新建文件夹");remoteCard(form,"mkdir");
            auto *cancel=control("取消");remoteHeader(form,cancel);
            auto *edit=new QLineEdit;edit->setObjectName("remoteFolderName");edit->setAccessibleName("文件夹名称");
            edit->setMaxLength(255);edit->setMinimumHeight(compact?62:80);edit->setPlaceholderText("文件夹名称");
            form.body->addWidget(edit);auto *msg=remoteLabel();form.body->addWidget(msg);form.body->addStretch();
            auto *actions=new QHBoxLayout;form.pinActions(actions);
            auto *commit=remoteButton(actions,"创建","remoteCreateFolder",true);
            auto *keyboard=dockKeyboard(&form,static_cast<QVBoxLayout*>(form.layout()),nullptr,{edit});
            commit->setEnabled(false);
            connect(edit,&QLineEdit::textChanged,&form,[&](const QString &value){
                bool valid=!value.trimmed().isEmpty()&&value!="."&&value!=".."&&value.toUtf8().size()<=255;
                for(QChar c:value)if(c=='/'||c=='\\'||c.unicode()<32||c.unicode()==127)valid=false;
                if(server["protocol"]=="smb"){
                    if(value.endsWith(' ')||value.endsWith('.'))valid=false;
                    for(QChar c:value)if(QStringLiteral(":*?\"<>|").contains(c))valid=false;
                }
                commit->setEnabled(valid);msg->setText(valid||value.isEmpty()?QString():QStringLiteral("请输入有效的文件夹名称"));
            });
            connect(cancel,&QPushButton::clicked,&form,&QDialog::reject);
            connect(commit,&QPushButton::clicked,&form,[&]{
                const QString name=edit->text();
                const QString expected=current.isEmpty()?name:current+"/"+name;
                keyboard->dismiss();commit->setEnabled(false);cancel->setEnabled(false);edit->setEnabled(false);msg->setText("正在创建…");
                request(&form,"remote-mkdir",{{"server",server["id"]},{"folder",current},{"name",name}},[&,expected](QJsonObject r){
                    if(!r.contains("error")&&r["folder"].toString()==expected){created=expected;form.accept();return;}
                    edit->setEnabled(true);cancel->setEnabled(true);commit->setEnabled(true);
                    msg->setText(r["error"].toString("文件夹响应无效，请刷新目录确认。"));
                });
            });
            QTimer::singleShot(0,&form,[=]{keyboard->openFor(edit);});
            if(form.exec()==QDialog::Accepted&&!created.isEmpty())browse(created);
        });
        connect(ok,&QPushButton::clicked,&d,[&]{
            if(!ready||!ok->isEnabled())return;
            if(!data["selected"].isArray()){d.accept();return;}
            const int token=++generation;
            const auto location=current;
            const auto hint=status->text();
            const auto setChecking=[&](bool busy){
                ready=!busy;
                list->setEnabled(!busy);ok->setEnabled(!busy);
                create->setEnabled(!busy);refresh->setEnabled(!busy);
                up->setEnabled(!busy&&!current.isEmpty());root->setEnabled(!busy&&!current.isEmpty());
                open->setEnabled(!busy&&!chosen.isEmpty());
            };
            setChecking(true);
            copyConflicts=false;
            status->setStyleSheet({});status->setText("正在检查同名文件…");
            QJsonObject check=data;check["server"]=server["id"];check["folder"]=location;
            activeConflict=request(&requestScope,"remote-conflicts",check,[&,token,location,hint,setChecking](QJsonObject plan){
                if(generation!=token||current!=location||!d.isVisible()||d.property("sheetLeaving").toBool())return;
                const auto rows=plan["conflicts"].toArray();
                bool valid=plan["conflicts"].isArray()&&rows.size()<=4000;
                for(const auto &v:rows){
                    const auto o=v.toObject();
                    if(o["name"].toString().isEmpty()){valid=false;break;}
                }
                if(plan.contains("error")||!valid){
                    status->setStyleSheet("color:#d34f4f");
                    status->setText(plan["error"].toString("无法确认是否有同名文件。")+" 请再次点「存到这里」重试。");
                    setChecking(false);return;
                }
                if(!rows.isEmpty()){
                    const bool copy=confirmRemoteCopies(&d,rows);
                    if(generation!=token||!d.isVisible()||d.property("sheetLeaving").toBool())return;
                    if(!copy){status->setText(hint);setChecking(false);return;}
                    copyConflicts=true;
                }
                d.accept();
            });
        });
        browse("");const int decision=d.exec();++generation;
        if(activeConflict&&activeConflict->state()!=QProcess::NotRunning)activeConflict->kill();
        if(activeBrowse&&activeBrowse->state()!=QProcess::NotRunning)activeBrowse->kill();
        if(decision!=QDialog::Accepted)return false;
        data["server"]=server["id"];data["folder"]=current;
        data.remove("conflict_policy");data.remove("approved_conflicts");
        if(copyConflicts)data["conflict_policy"]="copy";
        shown=server["name"].toString()+" · "+scopedPath(current);return true;
    }
    struct RemoteProbe { QString state,reason; quint64 version=0; };
    QHash<QString,RemoteProbe> remoteProbes;
    QSet<QString> remoteInFlight, remoteInvalidated;
    quint64 remoteProbeVersion=0;
    std::function<void()> remoteProbeUpdated;
public:
    void remoteStorage(QJsonObject data={}){
        using namespace TouchSettings;
        const bool sharing=!data.isEmpty();bool manage=!sharing;QString testNewId;
        for(;;){
            RemoteDialog d(owner,manage?"远程存储":"选择远程存储");remoteCard(d,manage?"manage":"servers");
            auto *list=remoteList(d);list->setObjectName("remoteServers");d.body->addWidget(list,1);
            auto *status=remoteLabel("正在读取连接…");d.body->addWidget(status);
            auto *bar=new QHBoxLayout;d.pinActions(bar);
            auto *back=control("返回");remoteHeader(d,back,"已保存的连接");
            auto *test=remoteButton(bar,"测试","remoteTest"),
                 *del=remoteButton(bar,"移除","remoteRemove"),*edit=remoteButton(bar,"编辑","remoteEdit"),
                 *add=remoteButton(bar,manage?"添加远程存储":"存储设置","remoteManage",manage);
            auto *browseButton=remoteButton(bar,"打开远程存储","remoteBrowse",true);
            browseButton->setVisible(!manage);browseButton->setEnabled(false);
            if(!manage){del->hide();edit->hide();}
            add->setEnabled(true);del->setEnabled(false);edit->setEnabled(false);test->setEnabled(false);
            connect(back,&QPushButton::clicked,&d,&QDialog::reject);
            QString op;QJsonObject selected;QJsonArray profiles,protocols;
            auto leave=[&](QString action){op=action;int i=list->currentRow();selected=(i>=0&&i<profiles.size())?profiles.at(i).toObject():QJsonObject{};d.accept();};
            connect(add,&QPushButton::clicked,&d,[&]{leave("manage");});
            connect(edit,&QPushButton::clicked,&d,[&]{leave("edit");});
            connect(del,&QPushButton::clicked,&d,[&]{leave("remove");});
            connect(list,&QListWidget::currentRowChanged,&d,[&](int i){
                edit->setEnabled(i>=0);del->setEnabled(i>=0);
                test->setEnabled(i>=0&&list->item(i)->data(Qt::UserRole+1).toBool());
                if(i>=0)status->setText(list->item(i)->data(Qt::UserRole).toString());
            });
            auto updateBrowse=[&]{
                const auto *item=list->currentItem();
                const auto state=item?item->data(Qt::UserRole+2).toString():QString();
                browseButton->setEnabled(!manage&&item&&(state=="available"||state=="browseable"||
                    (state=="pending"&&!item->data(Qt::UserRole+3).toBool())));
            };
            connect(list,&QListWidget::currentRowChanged,&d,[&](int current){
                for(int i=0;i<list->count();++i)if(auto *row=list->itemWidget(list->item(i))){
                    row->setProperty("chosen",i==current);row->style()->unpolish(row);row->style()->polish(row);
                }
                updateBrowse();
            });
            connect(browseButton,&QPushButton::clicked,&d,[&]{leave("browse");});
            // Selection is drawn only by the rounded row; normal keyboard navigation
            // and the high-contrast selected outline remain intact.
            auto mark=[&](int i,const QString &label,const QString &detail,const QColor &color){
                auto *item=list->item(i);auto o=profiles.at(i).toObject();
                item->setData(Qt::AccessibleTextRole,o["name"].toString()+" · "+protocolTitle(o["protocol"].toString())+" · "+label);
                item->setData(Qt::UserRole+4,label);
                item->setData(Qt::UserRole,detail);
                auto *row=list->itemWidget(item);
                if(!row){
                    row=new QFrame;row->setObjectName("remoteRow");
                    row->setProperty("chosen",list->currentRow()==i);
                    row->setAttribute(Qt::WA_TransparentForMouseEvents);
                    auto *line=new QHBoxLayout(row);line->setContentsMargins(18,7,18,7);
                    auto *copy=new QVBoxLayout;copy->setSpacing(2);line->addLayout(copy,1);
                    auto *title=remoteLabel();title->setWordWrap(false);title->setObjectName("remoteItemTitle");
                    auto *meta=remoteLabel();meta->setWordWrap(false);meta->setObjectName("remoteItemSubtitle");
                    auto *badge=remoteLabel();badge->setWordWrap(false);badge->setObjectName("remoteItemStatus");
                    copy->addWidget(title);copy->addWidget(meta);line->addWidget(badge);
                    list->setItemWidget(item,row);
                }
                auto *title=row->findChild<QLabel*>("remoteItemTitle");
                auto *meta=row->findChild<QLabel*>("remoteItemSubtitle");
                const auto titleText=o["name"].toString();
                const auto metaText=protocolTitle(o["protocol"].toString())+"  ·  "+o["directory"].toString("/");
                const int textWidth=qMax(100,list->viewport()->width()-264);
                title->setText(title->fontMetrics().elidedText(titleText,Qt::ElideRight,textWidth));
                meta->setText(meta->fontMetrics().elidedText(metaText,Qt::ElideMiddle,textWidth));
                item->setToolTip(titleText+"\n"+metaText+"\n"+detail);
                auto *badge=row->findChild<QLabel*>("remoteItemStatus");
                badge->setText("● "+label);badge->setStyleSheet("color:"+color.name());
                if(list->currentRow()==i)status->setText(detail);
                updateBrowse();
            };
            QList<int> queue;
            QHash<int,quint64> awaiting;
            auto profileId=[&](int row){return profiles.at(row).toObject()["id"].toString();};
            auto showProbe=[&](int row,const RemoteProbe &probe,bool cached=false){
                const bool browseable=probe.state=="browseable";
                const auto green=probe.state=="available",yellow=probe.state=="degraded";
                list->item(row)->setData(Qt::UserRole+3,false);
                list->item(row)->setData(Qt::UserRole+2,probe.state);
                mark(row,(cached?QString("上次："):QString())+(browseable?"可浏览":green?"可用":yellow?"读写异常":"不可用"),
                    browseable?probe.reason:green?"起始目录读写通过。":probe.reason+"（点选重试）",
                    (green||browseable)?QColor("#27a567"):yellow?QColor("#cc8b12"):QColor("#e05050"));
            };
            auto check=[&](int i,bool first){
                if(!profiles.at(i).toObject()["supported"].toBool(true)||awaiting.contains(i))return;
                if(first){list->item(i)->setData(Qt::UserRole+3,true);queue.removeAll(i);queue.prepend(i);}else if(!queue.contains(i))queue.append(i);
                list->item(i)->setData(Qt::UserRole+2,"pending");
                mark(i,"待检查","即将验证远程目录的读写能力。",QColor("#88939f"));
            };
            auto pump=[&]{
                for(auto it=awaiting.begin();it!=awaiting.end();){
                    const auto probe=remoteProbes.value(profileId(it.key()));
                    if(!remoteInFlight.contains(profileId(it.key()))&&probe.version>=it.value()){
                        showProbe(it.key(),probe);it=awaiting.erase(it);
                    }else if(!remoteInFlight.contains(profileId(it.key()))){
                        const int row=it.key();it=awaiting.erase(it);check(row,true);
                    }else ++it;
                }
                while(!queue.isEmpty()){
                    const int row=queue.first();const auto key=profileId(row);
                    if(!remoteInFlight.contains(key)&&remoteInFlight.size()>=3)break;
                    queue.removeFirst();
                    mark(row,"检查中","正在验证连接和读写，可继续操作。",QColor("#88939f"));
                    if(remoteInFlight.contains(key)){awaiting[row]=remoteProbes.value(key).version+1;continue;}
                    const quint64 version=++remoteProbeVersion;
                    awaiting[row]=version;remoteInFlight.insert(key);
                    request(this,"remote-probe",{{"server",key}},[this,key,version](QJsonObject r){
                        const auto status=r["status"].toString();
                        const QString state=r["browse_only"].toBool()?"browseable":status=="green"?"available":status=="yellow"?"degraded":"unavailable";
                        const auto reason=r["message"].toString(r["error"].toString("未收到有效的读写检测结果，临时探测文件的清理状态未知"));
                        if(!remoteInvalidated.remove(key))remoteProbes[key]={state,reason,version};
                        remoteInFlight.remove(key);
                        if(remoteProbeUpdated)remoteProbeUpdated();
                    });
                }
            };
            remoteProbeUpdated=[&d,&pump]{QTimer::singleShot(0,&d,[&d,&pump]{if(d.isVisible())pump();});};
            connect(test,&QPushButton::clicked,&d,[&]{int i=list->currentRow();if(i>=0){check(i,true);pump();}});
            connect(list,&QListWidget::itemClicked,&d,[&](QListWidgetItem *i){
                if(!i->data(Qt::UserRole+1).toBool())return;
                const auto state=i->data(Qt::UserRole+2).toString();
                if(state=="degraded"||state=="unavailable"){check(list->row(i),true);pump();}
            });
            request(&d,"remote-list",{},[&](QJsonObject r){
                if(r.contains("error")||!r["servers"].isArray()){status->setText(r["error"].toString("读取存储列表失败"));return;}
                profiles=r["servers"].toArray();protocols=r["protocols"].toArray();
                if(!protocols.isEmpty())remoteProtocolMetadata=protocols;
                add->setEnabled(true);
                status->setText(profiles.isEmpty()?(manage?"尚未添加远程存储。":"尚未添加远程存储，请前往设置添加。"):
                    (manage?"选择一项即可编辑或移除。":"点选远程存储以浏览文件夹。"));
                for(int i=0;i<profiles.size();i++){
                    auto o=profiles.at(i).toObject();auto *item=new QListWidgetItem(list);
                    item->setSizeHint(QSize(0,owner->height()<850?88:127));bool supported=o["supported"].toBool(true);
                    item->setData(Qt::UserRole+1,supported);
                    if(supported){
                        const auto old=remoteProbes.value(profileId(i));
                        if(!manage||profileId(i)==testNewId||remoteInFlight.contains(profileId(i)))check(i,false);
                        else if(old.version)showProbe(i,old,true);
                        else mark(i,"未测试","选中后点测试，验证此位置能否读写。",QColor("#88939f"));
                    }
                    else mark(i,"不可用","本机缺少此协议的支持。",QColor("#e05050"));
                }
                if(manage&&!testNewId.isEmpty())for(int i=0;i<profiles.size();++i)if(profileId(i)==testNewId){list->setCurrentRow(i);break;}
                testNewId.clear();pump();
            });
            const int decision=d.exec();
            remoteProbeUpdated={};
            if(decision!=QDialog::Accepted){if(sharing&&manage){manage=false;continue;}return;}
            // Running probes are detached from dialog lifetime; bounded and deduplicated across re-entry.
            if(op=="manage"){if(!manage){manage=true;continue;}
                editRemote({},protocols,&testNewId);continue;}
            if(op=="edit"){
                if(editRemote(selected,protocols)){
                    const auto id=selected["id"].toString();
                    remoteProbes.remove(id);
                    if(remoteInFlight.contains(id))remoteInvalidated.insert(id);
                }
                continue;
            }
            if(op=="remove"){
                CardDialog confirm(owner,"移除远程存储？",850);remoteCard(confirm,"remove");
                auto *note=remoteLabel("仅移除本机保存的连接，不会删除远程文件。\n"+selected["name"].toString());
                confirm.body->addWidget(note);auto *actions=new QHBoxLayout;confirm.pinActions(actions);
                auto *no=remoteButton(actions,"取消","remoteCancel"),*yes=remoteButton(actions,"移除","remoteDeleteConfirm");
                connect(no,&QPushButton::clicked,&confirm,&QDialog::reject);
                connect(yes,&QPushButton::clicked,&confirm,[&]{
                    yes->setEnabled(false);no->setEnabled(false);
                    request(&confirm,"remote-delete",{{"server",selected["id"]}},[&](QJsonObject r){
                        if(!r.contains("error")){confirm.accept();return;}
                        note->setText(r["error"].toString());no->setEnabled(true);yes->setEnabled(true);});
                });
                if(confirm.exec()==QDialog::Accepted){
                    const auto id=selected["id"].toString();remoteProbes.remove(id);
                    if(remoteInFlight.contains(id))remoteInvalidated.insert(id);
                }
                continue;
            }
            if(op=="browse"){QString shown;if(!pickRemoteFolder(selected,data,shown))continue;
                QString base=selected["directory"].toString("/");
                const auto protocol=selected["protocol"].toString();
                if(protocol=="smb"&&!selected["share"].toString().isEmpty())
                    base="/"+selected["share"].toString()+(base.startsWith('/')?base:"/"+base);
                remoteOrigin=selected["name"].toString()+" · "+base;if(!remoteOrigin.endsWith('/'))remoteOrigin+='/';
                QString message="目的地："+shown;
                if(data["conflict_policy"]=="copy")message+="\n同名文件：保留原件，创建副本。";
                if(protocol=="ftp"||protocol=="ftps")message+="\n将在所选目录内新建 DigiBack 批次文件夹。";
                launch("remote-send","发送到远程存储","开始发送",message,data);return;}
        }
    }
