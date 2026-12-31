#include "platform/private_file.hpp"
#include <windows.h>
#include <aclapi.h>
#include <filesystem>
#include <memory>
#include <sddl.h>
#include <stdexcept>
#include <system_error>
#include <type_traits>
#include <vector>
namespace cloudy {
namespace {
[[noreturn]] void fail(const char *operation, DWORD error = GetLastError()) {
    throw std::system_error(static_cast<int>(error), std::system_category(), operation);
}
struct HandleClose {
    void operator()(HANDLE handle) const {
        if (handle != INVALID_HANDLE_VALUE)
            CloseHandle(handle);
    }
};
using Handle = std::unique_ptr<std::remove_pointer_t<HANDLE>, HandleClose>;
struct LocalDelete {
    void operator()(void *memory) const {
        LocalFree(memory);
    }
};
template <class T> using Local = std::unique_ptr<T, LocalDelete>;
class CurrentUser {
    std::vector<std::byte> storage_;

  public:
    CurrentUser() {
        HANDLE raw = nullptr;
        if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &raw))
            fail("open process token");
        const Handle token(raw);
        DWORD size = 0;
        GetTokenInformation(token.get(), TokenUser, nullptr, 0, &size);
        if (GetLastError() != ERROR_INSUFFICIENT_BUFFER)
            fail("size process user");
        storage_.resize(size);
        if (!GetTokenInformation(token.get(), TokenUser, storage_.data(), size, &size))
            fail("read process user");
    }
    PSID sid() const {
        return reinterpret_cast<const TOKEN_USER *>(storage_.data())->User.Sid;
    }
    std::wstring text() const {
        wchar_t *raw = nullptr;
        if (!ConvertSidToStringSidW(sid(), &raw))
            fail("format process user");
        const Local<wchar_t> owned(raw);
        return raw;
    }
};
// SYSTEM and Administrators can read any local file, so granting them access
// does not widen exposure. Any other grantee, or an unknown ACE type, does.
bool restricted(HANDLE file, const CurrentUser &user) {
    PSID owner = nullptr;
    PACL dacl = nullptr;
    PSECURITY_DESCRIPTOR raw = nullptr;
    const auto status =
        GetSecurityInfo(file, SE_FILE_OBJECT, OWNER_SECURITY_INFORMATION | DACL_SECURITY_INFORMATION,
                        &owner, nullptr, &dacl, nullptr, &raw);
    if (status != ERROR_SUCCESS)
        fail("read private file permissions", status);
    const Local<void> descriptor(raw);
    if (!owner || !EqualSid(owner, user.sid()) || !dacl)
        return false;
    for (DWORD i = 0; i < dacl->AceCount; ++i) {
        void *entry = nullptr;
        if (!GetAce(dacl, i, &entry))
            fail("read private file permission entry");
        const auto type = static_cast<const ACE_HEADER *>(entry)->AceType;
        if (type == ACCESS_DENIED_ACE_TYPE)
            continue;
        if (type != ACCESS_ALLOWED_ACE_TYPE)
            return false;
        const PSID grantee = &static_cast<ACCESS_ALLOWED_ACE *>(entry)->SidStart;
        if (!EqualSid(grantee, user.sid()) && !IsWellKnownSid(grantee, WinLocalSystemSid) &&
            !IsWellKnownSid(grantee, WinBuiltinAdministratorsSid))
            return false;
    }
    return true;
}
} // namespace
bool read_private_file(const std::string &path, std::span<std::byte> contents) {
    // Open a reparse point itself, so a symbolic link is rejected, not followed.
    const Handle file(CreateFileW(std::filesystem::path(path).c_str(), GENERIC_READ | READ_CONTROL,
                                  FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                                  FILE_FLAG_OPEN_REPARSE_POINT, nullptr));
    if (file.get() == INVALID_HANDLE_VALUE)
        fail("open private file");
    if (GetFileType(file.get()) != FILE_TYPE_DISK)
        return false;
    BY_HANDLE_FILE_INFORMATION info{};
    if (!GetFileInformationByHandle(file.get(), &info))
        fail("stat private file");
    if ((info.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)) ||
        info.nFileSizeHigh || info.nFileSizeLow != contents.size() ||
        !restricted(file.get(), CurrentUser{}))
        return false;
    DWORD count = 0;
    if (!ReadFile(file.get(), contents.data(), static_cast<DWORD>(contents.size()), &count,
                  nullptr))
        fail("read private file");
    if (count != contents.size())
        throw std::runtime_error("short private file read");
    return true;
}
void create_private_file(const std::string &path, std::span<const std::byte> contents) {
    // Name the owner explicitly: elevated processes default to Administrators.
    const auto user = CurrentUser{}.text();
    const auto sddl = L"O:" + user + L"D:P(A;;FA;;;" + user + L")";
    PSECURITY_DESCRIPTOR raw = nullptr;
    if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(sddl.c_str(), SDDL_REVISION_1, &raw,
                                                              nullptr))
        fail("build private file permissions");
    const Local<void> descriptor(raw);
    SECURITY_ATTRIBUTES security{sizeof(security), raw, FALSE};
    const Handle file(CreateFileW(std::filesystem::path(path).c_str(), GENERIC_WRITE, 0, &security,
                                  CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr));
    if (file.get() == INVALID_HANDLE_VALUE)
        fail("create private file");
    DWORD count = 0;
    if (!WriteFile(file.get(), contents.data(), static_cast<DWORD>(contents.size()), &count,
                   nullptr))
        fail("write private file");
    if (count != contents.size())
        throw std::runtime_error("short private file write");
}
} // namespace cloudy
