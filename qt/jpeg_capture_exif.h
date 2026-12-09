#pragma once

#include <QByteArray>
#include <QDateTime>
#include <QFile>
#include <QImage>
#include <QJsonObject>
#include <QSaveFile>
#include <QTimeZone>
#include <QtEndian>
#include <algorithm>
#include <cmath>
#include <numeric>
#include <vector>

namespace JpegCaptureExif {
namespace Detail {

struct CaptureTime {
    QByteArray civil;
    QByteArray offset;
    QByteArray subseconds;
};

inline QDateTime captureUtc(double ms) {
    constexpr double lastFourDigitYearMs = 253402300799999.0;
    if (ms < 0 || ms > lastFourDigitYearMs || std::floor(ms) != ms)
        return {};
    return QDateTime::fromMSecsSinceEpoch(qint64(ms), QTimeZone::utc());
}

inline CaptureTime captureTime(const QDateTime &time) {
    const int offset=time.offsetFromUtc(), minutes=std::abs(offset)/60;
    const auto zone=QByteArray(1,offset<0?'-':'+')+
                    QByteArray::number(minutes/60).rightJustified(2,'0')+":"+
                    QByteArray::number(minutes%60).rightJustified(2,'0');
    return {time.toString("yyyy:MM:dd HH:mm:ss").toLatin1(), zone,
            QByteArray::number(time.time().msec()).rightJustified(3, '0')};
}

// The outer classic TIFF is independent of the Phase One maker note. Read
// only its header, the two directories, and the 20-byte EXIF ASCII value.
inline bool readIiqTime(QFile &file, QByteArray &civil) {
    const auto header = file.read(8);
    const bool little = header.startsWith(QByteArray("II*\0", 4));
    if (header.size() != 8 || (!little && !header.startsWith(QByteArray("MM\0*", 4))))
        return false;
    const auto u16 = [little](const char *p) {
        return little ? qFromLittleEndian<quint16>(p) : qFromBigEndian<quint16>(p);
    };
    const auto u32 = [little](const char *p) {
        return little ? qFromLittleEndian<quint32>(p) : qFromBigEndian<quint32>(p);
    };
    const auto readAt = [&](qint64 offset, qint64 length) -> QByteArray {
        if (offset < 8 || offset + length > file.size() || !file.seek(offset))
            return {};
        return file.read(length);
    };
    quint32 offset = u32(header.constData() + 4);
    for (const quint16 tag : {0x8769, 0x9003}) {
        const auto count = readAt(offset, 2);
        if (count.size() != 2)
            return false;
        const int length = 12 * u16(count.constData());
        const auto directory = readAt(qint64(offset) + 2, length + 4);
        if (directory.size() != length + 4)
            return false;
        const char *match = nullptr;
        for (int i = 0; i < length; i += 12) {
            const char *entry = directory.constData() + i;
            if (u16(entry) == tag) {
                if (match)
                    return false;
                match = entry;
            }
        }
        if (!match)
            return true; // No outer DateTimeOriginal.
        if (u16(match + 2) != (tag == 0x8769 ? 4 : 2) ||
            u32(match + 4) != (tag == 0x8769 ? 1u : 20u))
            return false;
        offset = u32(match + 8);
    }
    const auto text = readAt(offset, 20);
    if (text.size() != 20 || text.back() != '\0')
        return false;
    const auto date = QString::fromLatin1(text.constData(), 10);
    const auto time = QString::fromLatin1(text.constData() + 11, 8);
    if (text[10] != ' ' || QDate::fromString(date, "yyyy:MM:dd").toString("yyyy:MM:dd") != date ||
        QTime::fromString(time, "HH:mm:ss").toString("HH:mm:ss") != time)
        return false;
    civil = text.left(19);
    return true;
}

template <typename T>
inline QByteArray littleEndian(T value) {
    QByteArray bytes(sizeof(T), '\0');
    qToLittleEndian(value, bytes.data());
    return bytes;
}

struct Entry {
    quint16 tag;
    quint16 type;
    quint32 count;
    QByteArray data;
};

inline Entry shortEntry(quint16 tag, quint16 value) {
    return {tag, 3, 1, littleEndian(value)};
}

inline Entry longEntry(quint16 tag, quint32 value) {
    return {tag, 4, 1, littleEndian(value)};
}

inline Entry rationalEntry(quint16 tag, quint32 numerator, quint32 denominator) {
    const auto divisor = std::gcd(numerator, denominator);
    return {tag, 5, 1, littleEndian(numerator / divisor) + littleEndian(denominator / divisor)};
}

inline Entry asciiEntry(quint16 tag, QByteArray text) {
    text.append('\0');
    return {tag, 2, quint32(text.size()), text};
}

inline int directorySize(const std::vector<Entry> &entries) {
    return 2 + 12 * int(entries.size()) + 4;
}

inline void writeDirectory(QByteArray &tiff, int offset, std::vector<Entry> &entries) {
    std::sort(entries.begin(), entries.end(), [](const Entry &a, const Entry &b) {
        return a.tag < b.tag;
    });
    QByteArray directory = littleEndian(quint16(entries.size()));
    for (const auto &entry : entries) {
        directory += littleEndian(entry.tag);
        directory += littleEndian(entry.type);
        directory += littleEndian(entry.count);
        if (entry.data.size() <= 4) {
            directory += entry.data.leftJustified(4, '\0');
        } else {
            if (tiff.size() % 2)
                tiff.append('\0');
            directory += littleEndian(quint32(tiff.size()));
            tiff += entry.data;
        }
    }
    directory += littleEndian(quint32(0)); // No subsequent IFD or thumbnail.
    tiff.replace(offset, directory.size(), directory);
}

inline QByteArray identityText(const QJsonValue &value) {
    const auto text = value.toString();
    if (text.size() > 128)
        return {};
    for (const auto ch : text) {
        if (ch.unicode() < 0x20 || ch.unicode() > 0x7e || ch == '/' || ch == '\\' || ch == ':')
            return {};
    }
    return text.trimmed().toLatin1();
}

inline void appendIdentity(std::vector<Entry> &primary, const QJsonObject &meta) {
    auto make = identityText(meta["file_make"]);
    auto model = identityText(meta["file_model"]);
    if (make.isEmpty())
        make = identityText(meta["make"]);
    const auto descriptor = identityText(meta["model"]);
    const auto id = meta["model_id"].toInt();
    // Live metadata has the discovered model name and ID, but no make field.
    const bool phaseOne =
        (id == 0x42 && descriptor.compare("LightPhase", Qt::CaseInsensitive) == 0) ||
        (id == 0x50 && (descriptor == "H 25" || descriptor == "H25")) ||
        (id == 0x52 && descriptor.compare("P25", Qt::CaseInsensitive) == 0);
    if (model.isEmpty() && (phaseOne || !make.isEmpty()))
        model = descriptor;
    if (make.isEmpty() && phaseOne)
        make = "Phase One";
    if (!make.isEmpty())
        primary.push_back(asciiEntry(0x010f, make));
    if (!model.isEmpty())
        primary.push_back(asciiEntry(0x0110, model));
}

inline void appendOpticalValue(std::vector<Entry> &exif, quint16 tag,
                               const QJsonValue &value, double maximum) {
    constexpr quint32 scale = 10000;
    const double number = value.toDouble();
    if (std::isfinite(number) && number >= 1.0 / scale && number <= maximum)
        exif.push_back(rationalEntry(tag, quint32(std::llround(number * scale)), scale));
}

inline QByteArray app1(QSize size, int dpmX, int dpmY, const QJsonObject &meta,
                       const CaptureTime &capture) {
    std::vector<Entry> primary{
        shortEntry(0x0112, 1), // Orientation: already applied to the raster.
        rationalEntry(0x011a, quint32(dpmX), 100),
        rationalEntry(0x011b, quint32(dpmY), 100),
        shortEntry(0x0128, 3), // Resolution unit: centimeters.
        asciiEntry(0x0131, "DigiBack Carrier"),
        shortEntry(0x0213, 1), // JPEG chroma samples are centered.
    };
    appendIdentity(primary, meta);

    std::vector<Entry> exif{
        {0x9000, 7, 4, QByteArray("0231")}, // ExifVersion
        {0x9101, 7, 4, QByteArray("\1\2\3\0", 4)}, // Y, Cb, Cr
        {0xa000, 7, 4, QByteArray("0100")}, // FlashpixVersion
        shortEntry(0xa001, 1), // Renderer output is sRGB.
        longEntry(0xa002, quint32(size.width())),
        longEntry(0xa003, quint32(size.height())),
    };
    const int iso = meta["iso"].toInt();
    if (iso > 0 && iso < 65535) { // 65535 is the overflow sentinel.
        exif.push_back(shortEntry(0x8827, quint16(iso))); // PhotographicSensitivity
        exif.push_back(shortEntry(0x8830, 3)); // SensitivityType: ISO speed
        exif.push_back(longEntry(0x8833, quint32(iso))); // ISOSpeed
    }
    appendOpticalValue(exif, 0x829d, meta["f_number"], 1024);
    appendOpticalValue(exif, 0x920a, meta["focal_length_mm"], 100000);
    // Do not substitute CCD integration for shutter duration. For captured
    // photos, the appliance uses host transfer completion as its capture time.
    if (!capture.civil.isEmpty())
        exif.push_back(asciiEntry(0x9003, capture.civil));
    if (!capture.offset.isEmpty()) {
        exif.push_back(asciiEntry(0x9011, capture.offset));
        exif.push_back(asciiEntry(0x9291, capture.subseconds));
        const QByteArray source=QByteArray("ASCII\0\0\0",8)+(meta["capture_protocol"]=="enhanced"
            ? "Capture timestamp assigned from host receipt of first image data."
            : "Capture timestamp assigned from host transfer completion.");
        exif.push_back({0x9286, 7, quint32(source.size()), source});
    }

    constexpr int primaryOffset = 8;
    const int exifOffset = primaryOffset + directorySize(primary) + 12; // ExifIFD pointer entry
    primary.push_back(longEntry(0x8769, exifOffset));
    QByteArray tiff("II*\0", 4);
    tiff += littleEndian(quint32(primaryOffset));
    tiff.resize(exifOffset + directorySize(exif));
    writeDirectory(tiff, primaryOffset, primary);
    writeDirectory(tiff, exifOffset, exif);

    constexpr int identifierSize = 6;
    const auto length = 2 + identifierSize + tiff.size(); // Includes the length field itself.
    if (length > 65535)
        return {};
    QByteArray segment("\xff\xe1\0\0" "Exif\0\0", 4 + identifierSize);
    qToBigEndian(quint16(length), segment.data() + 2);
    segment += tiff;
    return segment;
}

// Qt's JPEG writer emits the marker header before the first scan. Buffer at
// most one marker segment, then forward the compressed scan bytes directly.
class JpegStream final : public QIODevice {
public:
    JpegStream(QSaveFile &output, const QByteArray &exif)
        : output(output), exif(exif) {
        open(QIODevice::WriteOnly | QIODevice::Unbuffered);
    }

    bool isSequential() const override { return true; }
    bool reachedScan() const { return inScan && !failed; }

protected:
    qint64 readData(char *, qint64) override { return -1; }

    qint64 writeData(const char *data, qint64 size) override {
        qint64 remaining = size;
        while (remaining > 0 && !inScan && !failed) {
            const int count = int(std::min<qint64>(remaining, needed - pending.size()));
            pending.append(data, count);
            data += count;
            remaining -= count;
            if (pending.size() == needed && !acceptHeader())
                failed = true;
        }
        if (!failed && inScan && remaining > 0 && output.write(data, remaining) != remaining)
            failed = true;
        return failed ? -1 : size;
    }

private:
    bool acceptHeader() {
        if (!sawStart) {
            if (pending != QByteArray("\xff\xd8", 2))
                return false;
            sawStart = true;
        } else {
            const auto marker = quint8(pending[1]);
            if (pending[0] != char(0xff) || marker < 0xc0 || marker == 0xd8 ||
                marker == 0xd9 || marker == 0xff || (marker >= 0xd0 && marker <= 0xd7))
                return false;
            if (needed == 4) {
                const int length = qFromBigEndian<quint16>(pending.constData() + 2);
                if (length < 2)
                    return false;
                needed = length + 2;
                if (needed > 4)
                    return true;
            }
            // Leave JFIF APP0 first. Replace any encoder EXIF while preserving
            // other metadata (including other kinds of APP1, ICC and COM).
            if (!inserted && marker != 0xe0) {
                if (output.write(exif) != exif.size())
                    return false;
                inserted = true;
            }
            if (marker == 0xe1 && pending.mid(4, 6) == QByteArray("Exif\0\0", 6)) {
                pending.clear();
                needed = 4;
                return true;
            }
            inScan = marker == 0xda;
        }
        if (output.write(pending) != pending.size())
            return false;
        pending.clear();
        needed = 4;
        return true;
    }

    QSaveFile &output;
    const QByteArray &exif;
    QByteArray pending;
    int needed = 2; // SOI, then a marker and its two-byte length.
    bool sawStart = false;
    bool inserted = false;
    bool inScan = false;
    bool failed = false;
};

} // namespace Detail

inline bool save(const QImage &image, const QString &path, const QJsonObject &meta, QString &error) {
    const double ms = meta["captured_at_unix_ms"].toDouble();
    const auto utc = Detail::captureUtc(ms);
    auto capture = ms > 0 && utc.isValid() ? Detail::captureTime(utc) : Detail::CaptureTime{};
    if (!capture.civil.isEmpty()) {
        if (meta["capture_protocol"]=="enhanced") {
            const QTimeZone zone(meta["captured_at_timezone"].toString().toUtf8());
            if(zone.isValid())capture=Detail::captureTime(utc.toTimeZone(zone));
        } else capture.offset = "+00:00";
    }
    const auto exif = Detail::app1(image.size(), image.dotsPerMeterX(), image.dotsPerMeterY(), meta, capture);
    if (exif.isEmpty()) {
        error = "EXIF APP1 exceeds JPEG segment size";
        return false;
    }
    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly)) {
        error = file.errorString();
        return false;
    }
    Detail::JpegStream stream(file, exif);
    if (!image.save(&stream, "JPEG", 95) || !stream.reachedScan()) {
        error = file.error() == QFileDevice::NoError ? QString("Qt JPEG encode or marker stream failed")
                                                      : file.errorString();
        return false;
    }
    if (!file.commit()) {
        error = file.errorString();
        return false;
    }
    return true;
}

// The source is the renderer's JPEG; destination may also be the source path.
// An empty timestamp in a valid IIQ removes the JPEG's provisional time.
inline QJsonObject synchronize(const QString &iiqPath, const QString &sourcePath,
                               const QString &destinationPath, QSize size, const QJsonObject &meta,
                               const QJsonObject &exportDetails = {}) {
    const auto failure = [](const QString &error) -> QJsonObject {
        return {{"status", "error"}, {"error", error}};
    };
    Detail::CaptureTime capture;
    QFile iiq(iiqPath);
    if (!iiq.open(QIODevice::ReadOnly))
        return failure("Cannot open IIQ for capture time: " + iiq.errorString());
    if (!Detail::readIiqTime(iiq, capture.civil))
        return failure("Cannot read IIQ outer EXIF DateTimeOriginal");

    const auto details = exportDetails["capture_time"].toObject();
    const auto offset = details["utc_offset_seconds"].toInt(86400);
    const double ms = details["unix_ms"].toDouble(-1);
    const auto utc = Detail::captureUtc(ms);
    if (!capture.civil.isEmpty() && !exportDetails["idempotent_existing"].toBool(true) &&
        details["civil_datetime"].toString().toLatin1() == capture.civil &&
        (!meta["captured_at_unix_ms"].isDouble() || meta["captured_at_unix_ms"].toDouble() == ms) &&
        utc.isValid() && offset > -86400 && offset < 86400 && offset % 60 == 0) {
        const auto reported = Detail::captureTime(utc.toOffsetFromUtc(offset));
        if (reported.civil == capture.civil)
            capture = reported;
    }

    if (size.isEmpty())
        return failure("Missing JPEG raster dimensions");
    const QImage density(1, 1, QImage::Format_RGB888); // Same default density as the renderer.
    const auto exif = Detail::app1(size, density.dotsPerMeterX(), density.dotsPerMeterY(), meta, capture);
    if (exif.isEmpty())
        return failure("EXIF APP1 exceeds JPEG segment size");

    QFile source(sourcePath);
    if (!source.open(QIODevice::ReadOnly))
        return failure(source.errorString());
    QSaveFile output(destinationPath);
    if (!output.open(QIODevice::WriteOnly))
        return failure(output.errorString());
    Detail::JpegStream stream(output, exif);
    QByteArray tail;
    while (!source.atEnd()) {
        const auto chunk = source.read(64 * 1024);
        if (chunk.isEmpty())
            return failure(source.errorString());
        if (stream.write(chunk) != chunk.size())
            return failure(output.error() == QFileDevice::NoError
                               ? QString("Invalid JPEG marker stream") : output.errorString());
        tail = chunk.size() >= 2 ? chunk.right(2) : (tail + chunk).right(2);
    }
    if (!stream.reachedScan() || tail != QByteArray("\xff\xd9", 2))
        return failure("Incomplete JPEG marker stream");
    source.close();
    if (!output.commit())
        return failure(output.errorString());
    if (capture.civil.isEmpty())
        return {{"status", "missing"}};
    return {{"status", "synchronized"}, {"civil_datetime", QString::fromLatin1(capture.civil)}};
}

} // namespace JpegCaptureExif
