#include "app/secrets.hpp"

#include <QtGlobal>

#ifdef Q_OS_WIN
#include <windows.h>
#include <dpapi.h>
#endif

namespace openspeak::app {

bool canProtect() {
#ifdef Q_OS_WIN
    return true;
#else
    return false;
#endif
}

QByteArray protect(const QByteArray& plain) {
#ifdef Q_OS_WIN
    DATA_BLOB in{static_cast<DWORD>(plain.size()), reinterpret_cast<BYTE*>(const_cast<char*>(plain.data()))};
    DATA_BLOB out{};
    if (!CryptProtectData(&in, L"OpenSpeak", nullptr, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &out))
        return {};
    QByteArray sealed{reinterpret_cast<const char*>(out.pbData), static_cast<qsizetype>(out.cbData)};
    LocalFree(out.pbData);
    return sealed;
#else
    return plain;
#endif
}

QByteArray unprotect(const QByteArray& sealed) {
#ifdef Q_OS_WIN
    DATA_BLOB in{static_cast<DWORD>(sealed.size()), reinterpret_cast<BYTE*>(const_cast<char*>(sealed.data()))};
    DATA_BLOB out{};
    if (!CryptUnprotectData(&in, nullptr, nullptr, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &out))
        return {};
    QByteArray plain{reinterpret_cast<const char*>(out.pbData), static_cast<qsizetype>(out.cbData)};
    SecureZeroMemory(out.pbData, out.cbData);
    LocalFree(out.pbData);
    return plain;
#else
    return sealed;
#endif
}

}  // namespace openspeak::app
