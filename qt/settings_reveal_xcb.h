#pragma once

#include <QImage>
#include <QWindow>

#if defined(Q_OS_LINUX) && defined(__has_include)
#if __has_include(<xcb/xcb.h>)
#define PHASEONE_SETTINGS_REVEAL_XCB 1
#include <QGuiApplication>
#include <QLibrary>
#include <QSysInfo>
#include <xcb/xcb.h>
#include <array>
#include <cstdlib>
#include <limits>
#include <memory>
#endif
#endif

namespace TouchSettings {

// The parent clips the fixed-size tile at its top edge. The child has no
// QWidget, event selection, or input region, and belongs to a separate client.
class SettingsRevealXcb {
public:
    static constexpr int maxRows=128;
    static constexpr int maxBytes=1024*1024;

#ifdef PHASEONE_SETTINGS_REVEAL_XCB
    SettingsRevealXcb()=default;
    SettingsRevealXcb(const SettingsRevealXcb &)=delete;
    SettingsRevealXcb &operator=(const SettingsRevealXcb &)=delete;
    ~SettingsRevealXcb(){reset();}

    static bool supportedPlatform(){
        return QGuiApplication::platformName()==QStringLiteral("xcb")&&
               QSysInfo::ByteOrder==QSysInfo::LittleEndian;
    }

    // The caller has verified the raster and every pixel's opacity.
    bool prepare(QWindow *parent,const QImage &tile){
        if(connection||!supportedPlatform()||!parent||!parent->isExposed()||!parent->handle()||
           parent->devicePixelRatio()!=1||tile.devicePixelRatio()!=1||
           tile.format()!=QImage::Format_ARGB32_Premultiplied||
           tile.isNull()||tile.width()!=parent->width()||tile.height()>maxRows||
           tile.height()>parent->height()||tile.sizeInBytes()>maxBytes||
           parent->height()>std::numeric_limits<int16_t>::max()||
           tile.width()>std::numeric_limits<uint16_t>::max()||
           tile.bytesPerLine()!=tile.width()*4||!resolve())return false;

        const auto parentId=xcb_window_t(parent->winId());
        connection=xcb_connect_(nullptr,nullptr);
        if(!connection||xcb_connection_has_error_(connection)||!setup(parentId,parent->size(),tile)){
            reset();
            return false;
        }
        return true;
    }

    bool ready()const{return child!=XCB_NONE;}

    bool move(int y){
        if(!ready()||y<std::numeric_limits<int16_t>::min()||y>std::numeric_limits<int16_t>::max())
            return false;
        const uint32_t value=uint32_t(y);
        xcb_configure_window_(connection,child,XCB_CONFIG_WINDOW_Y,&value);
        if(!mapped){
            xcb_map_window_(connection,child);
            mapped=true;
        }
        // All checks and replies are confined to prepare(). This client has
        // no event loop or process-wide X error handler.
        return xcb_flush_(connection)>0;
    }

    void reset(){
        if(!connection)return;
        if(child!=XCB_NONE){
            if(mapped)xcb_unmap_window_(connection,child);
            xcb_destroy_window_(connection,child);
            xcb_flush_(connection);
        }
        // Default DestroyAll also releases the pixmap, GC and any resources
        // allocated before a setup failure.
        xcb_disconnect_(connection);
        connection=nullptr;
        child=XCB_NONE;
        mapped=false;
    }

private:
    QLibrary core{QStringLiteral("xcb"),1};
    QLibrary shape{QStringLiteral("xcb-shape"),0};
    xcb_connection_t *connection=nullptr;
    xcb_window_t child=XCB_NONE;
    bool mapped=false;

    // The single SHAPE entry point's public ABI (two uint8_t enum aliases).
    // Runtime-only libxcb-shape installations need no extension headers.
    using ShapeRectangles=xcb_void_cookie_t (*)(xcb_connection_t *,uint8_t,uint8_t,uint8_t,
                                               xcb_window_t,int16_t,int16_t,uint32_t,
                                               const xcb_rectangle_t *);
    ShapeRectangles shapeRectangles=nullptr;

#define SETTINGS_REVEAL_XCB_SYMBOLS(X) \
    X(xcb_connect) X(xcb_connection_has_error) X(xcb_disconnect) X(xcb_flush) \
    X(xcb_get_setup) X(xcb_setup_pixmap_formats_iterator) X(xcb_format_next) \
    X(xcb_setup_roots_iterator) X(xcb_screen_next) X(xcb_screen_allowed_depths_iterator) \
    X(xcb_depth_next) X(xcb_depth_visuals_iterator) X(xcb_visualtype_next) \
    X(xcb_get_input_focus) X(xcb_get_input_focus_reply) \
    X(xcb_get_geometry) X(xcb_get_geometry_reply) \
    X(xcb_get_window_attributes) X(xcb_get_window_attributes_reply) \
    X(xcb_intern_atom) X(xcb_intern_atom_reply) X(xcb_get_property) X(xcb_get_property_reply) \
    X(xcb_get_property_value) X(xcb_generate_id) X(xcb_request_check) \
    X(xcb_create_pixmap_checked) X(xcb_create_gc_checked) X(xcb_put_image_checked) \
    X(xcb_free_gc_checked) X(xcb_create_window_checked) \
    X(xcb_configure_window) X(xcb_map_window) X(xcb_unmap_window) X(xcb_destroy_window)
#define DECLARE(name) decltype(&name) name##_=nullptr;
    SETTINGS_REVEAL_XCB_SYMBOLS(DECLARE)
#undef DECLARE

    bool resolve(){
#define RESOLVE(name) if(!(name##_=reinterpret_cast<decltype(name##_)>(core.resolve(#name))))return false;
        SETTINGS_REVEAL_XCB_SYMBOLS(RESOLVE)
#undef RESOLVE
        shapeRectangles=reinterpret_cast<ShapeRectangles>(shape.resolve("xcb_shape_rectangles_checked"));
        return shapeRectangles!=nullptr;
    }
#undef SETTINGS_REVEAL_XCB_SYMBOLS

    bool checked(xcb_void_cookie_t cookie)const{
        std::unique_ptr<xcb_generic_error_t,decltype(&std::free)> error(
            xcb_request_check_(connection,cookie),std::free);
        return !error&&!xcb_connection_has_error_(connection);
    }

    bool ownsParent(xcb_window_t parent)const{
        // Qt normally uses DISPLAY too. Verify ownership in case it was
        // started with a different -display whose XIDs happen to overlap.
        constexpr char pidProperty[]="_NET_WM_PID";
        std::unique_ptr<xcb_intern_atom_reply_t,decltype(&std::free)> atom(
            xcb_intern_atom_reply_(connection,xcb_intern_atom_(connection,1,sizeof(pidProperty)-1,pidProperty),nullptr),
            std::free);
        if(!atom||atom->atom==XCB_ATOM_NONE)return false;
        std::unique_ptr<xcb_get_property_reply_t,decltype(&std::free)> pid(
            xcb_get_property_reply_(connection,xcb_get_property_(connection,0,parent,atom->atom,XCB_ATOM_CARDINAL,0,1),nullptr),
            std::free);
        return pid&&pid->type==XCB_ATOM_CARDINAL&&pid->format==32&&pid->value_len==1&&pid->bytes_after==0&&
               *static_cast<const uint32_t *>(xcb_get_property_value_(pid.get()))==uint32_t(QCoreApplication::applicationPid());
    }

    bool compatibleVisual(const xcb_setup_t *server,const xcb_get_geometry_reply_t &geometry,
                          xcb_visualid_t visual)const{
        if(geometry.depth!=24&&geometry.depth!=32)return false;
        bool formatMatches=false;
        for(auto format=xcb_setup_pixmap_formats_iterator_(server);format.rem;xcb_format_next_(&format)){
            if(format.data->depth==geometry.depth)
                formatMatches=format.data->bits_per_pixel==32&&format.data->scanline_pad==32;
        }
        if(!formatMatches)return false;
        for(auto screen=xcb_setup_roots_iterator_(server);screen.rem;xcb_screen_next_(&screen)){
            if(screen.data->root!=geometry.root)continue;
            for(auto depth=xcb_screen_allowed_depths_iterator_(screen.data);depth.rem;xcb_depth_next_(&depth)){
                if(depth.data->depth!=geometry.depth)continue;
                for(auto item=xcb_depth_visuals_iterator_(depth.data);item.rem;xcb_visualtype_next_(&item)){
                    const auto &v=*item.data;
                    if(v.visual_id==visual)
                        return v._class==XCB_VISUAL_CLASS_TRUE_COLOR&&v.red_mask==0xff0000&&
                               v.green_mask==0x00ff00&&v.blue_mask==0x0000ff;
                }
            }
        }
        return false;
    }

    bool setup(xcb_window_t parent,QSize size,const QImage &tile){
        const auto *server=xcb_get_setup_(connection);
        if(!server||server->image_byte_order!=XCB_IMAGE_ORDER_LSB_FIRST)return false;
        const auto geometryCookie=xcb_get_geometry_(connection,parent);
        const auto attributesCookie=xcb_get_window_attributes_(connection,parent);
        std::unique_ptr<xcb_get_geometry_reply_t,decltype(&std::free)> geometry(
            xcb_get_geometry_reply_(connection,geometryCookie,nullptr),std::free);
        std::unique_ptr<xcb_get_window_attributes_reply_t,decltype(&std::free)> attributes(
            xcb_get_window_attributes_reply_(connection,attributesCookie,nullptr),std::free);
        if(!geometry||!attributes||attributes->map_state!=XCB_MAP_STATE_VIEWABLE||
           geometry->width!=size.width()||geometry->height!=size.height()||
           !compatibleVisual(server,*geometry,attributes->visual)||!ownsParent(parent))return false;

        // Use the core request limit, even if BIG-REQUESTS is available.
        // The scanlines are already padded to 32 bits; no conversion/copy.
        const int payloadBytes=int(server->maximum_request_length)*4-int(sizeof(xcb_put_image_request_t));
        const int rowsPerRequest=payloadBytes/tile.bytesPerLine();
        if(rowsPerRequest<1)return false;
        const auto pixmap=xcb_generate_id_(connection);
        const auto gc=xcb_generate_id_(connection);
        // At most one upload per row and exactly five resource/shape
        // operations. Queue only checked requests; one read-only ordering
        // fence makes their outcomes available without a round-trip per check.
        std::array<xcb_void_cookie_t,maxRows+5> pending{};
        size_t count=0;
        pending[count++]=xcb_create_pixmap_checked_(connection,geometry->depth,pixmap,parent,tile.width(),tile.height());
        pending[count++]=xcb_create_gc_checked_(connection,gc,pixmap,0,nullptr);
        for(int y=0;y<tile.height();){
            const int rows=qMin(rowsPerRequest,tile.height()-y);
            pending[count++]=xcb_put_image_checked_(connection,XCB_IMAGE_FORMAT_Z_PIXMAP,pixmap,gc,
                    tile.width(),rows,0,y,0,geometry->depth,rows*tile.bytesPerLine(),tile.constScanLine(y));
            y+=rows;
        }
        pending[count++]=xcb_free_gc_checked_(connection,gc);

        const auto window=xcb_generate_id_(connection);
        const uint32_t values[]={pixmap,1,0}; // background pixmap, override-redirect, no event mask
        constexpr uint32_t mask=XCB_CW_BACK_PIXMAP|XCB_CW_OVERRIDE_REDIRECT|XCB_CW_EVENT_MASK;
        pending[count++]=xcb_create_window_checked_(connection,XCB_COPY_FROM_PARENT,window,parent,0,-tile.height(),
                    tile.width(),tile.height(),0,XCB_WINDOW_CLASS_INPUT_OUTPUT,XCB_COPY_FROM_PARENT,mask,values);
        // Input must be disabled successfully before publishing the unmapped child.
        constexpr uint8_t shapeSet=0,shapeInput=2;
        pending[count++]=shapeRectangles(connection,shapeSet,shapeInput,XCB_CLIP_ORDERING_UNSORTED,window,0,0,0,nullptr);
        std::unique_ptr<xcb_get_input_focus_reply_t,decltype(&std::free)> fence(
            xcb_get_input_focus_reply_(connection,xcb_get_input_focus_(connection),nullptr),std::free);
        if(!fence||xcb_connection_has_error_(connection))return false;
        // Drain all checked results, even after a failure. setup()'s caller
        // disconnects (DestroyAll) unless the entire sequence succeeded.
        bool ok=true;
        for(size_t i=0;i<count;++i)
            if(!checked(pending[i]))ok=false;
        if(!ok)return false;
        child=window;
        return true;
    }
#else
    static bool supportedPlatform(){return false;}
    bool prepare(QWindow *,const QImage &){return false;}
    bool ready()const{return false;}
    bool move(int){return false;}
    void reset(){}
#endif
};
}
