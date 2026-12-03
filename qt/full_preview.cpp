#include <QCoreApplication>
#include <QFile>
#include <QImage>

#include <libraw/libraw.h>
#include <cstdint>
#include <cstdio>
#include <memory>

int main(int argc,char **argv){
    QCoreApplication app(argc,argv);
    if(argc!=2)return 2;

    LibRaw raw;
    const auto check=[](int result){
        if(result==LIBRAW_SUCCESS)return true;
        std::fprintf(stderr,"%s\n",libraw_strerror(result));
        return false;
    };
    raw.imgdata.params.use_camera_wb=1;
    raw.imgdata.params.output_color=1;
    raw.imgdata.params.output_bps=8;
    // Full-size bilinear demosaic keeps large previews practical on the RK3566.
    raw.imgdata.params.user_qual=0;
    if(!check(raw.open_file(argv[1])))return 1;
    const auto &size=raw.imgdata.sizes;
    constexpr std::uint64_t maxPixels=180000000;
    if(!size.raw_width||!size.raw_height||std::uint64_t(size.raw_width)*size.raw_height>maxPixels){
        std::fputs("RAW dimensions out of range\n",stderr);
        return 1;
    }
    if(!check(raw.unpack())||!check(raw.dcraw_process()))return 1;

    int error=LIBRAW_SUCCESS;
    std::unique_ptr<libraw_processed_image_t,decltype(&LibRaw::dcraw_clear_mem)> pixels(
        raw.dcraw_make_mem_image(&error),LibRaw::dcraw_clear_mem);
    if(!check(error)||!pixels||pixels->type!=LIBRAW_IMAGE_BITMAP||pixels->colors!=3||
       pixels->bits!=8||!pixels->width||!pixels->height||
       std::uint64_t(pixels->width)*pixels->height*3>pixels->data_size)return 1;

    raw.recycle();
    const QImage image(pixels->data,pixels->width,pixels->height,pixels->width*3,QImage::Format_RGB888);
    QFile output;
    if(!output.open(stdout,QIODevice::WriteOnly)||!image.save(&output,"JPEG",92)||!output.flush()){
        std::fputs("Could not write the full-size JPEG preview\n",stderr);
        return 1;
    }
    return 0;
}
