#include "library_lock.hpp"
#include <system_error>
#ifdef _WIN32
#define NOMINMAX
#include <windows.h>
#else
#include <cerrno>
#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace bsquest {
namespace {
struct Lock {
#ifdef _WIN32
    HANDLE file=INVALID_HANDLE_VALUE;
    ~Lock(){if(file!=INVALID_HANDLE_VALUE)CloseHandle(file);}
#else
    int file=-1;
    ~Lock(){if(file>=0)::close(file);}
#endif
};
[[noreturn]] void failure(const char* operation,int error){
    throw std::system_error(error,
#ifdef _WIN32
        std::system_category(),
#else
        std::generic_category(),
#endif
        operation);
}
}
std::shared_ptr<void> tryLibraryMutation(const std::filesystem::path& path){
    if(path.empty()||!path.has_filename()||path.filename()=="."||path.filename()=="..")
        throw std::invalid_argument("Invalid library lock path");
    if(!path.parent_path().empty())std::filesystem::create_directories(path.parent_path());
    auto lock=std::make_shared<Lock>();
#ifdef _WIN32
    lock->file=CreateFileW(path.c_str(),GENERIC_READ|GENERIC_WRITE,FILE_SHARE_READ|FILE_SHARE_WRITE,
        nullptr,OPEN_ALWAYS,FILE_ATTRIBUTE_NORMAL|FILE_FLAG_OPEN_REPARSE_POINT,nullptr);
    if(lock->file==INVALID_HANDLE_VALUE)failure("Open library mutation lock",GetLastError());
    BY_HANDLE_FILE_INFORMATION info{};
    if(!GetFileInformationByHandle(lock->file,&info))failure("Inspect library mutation lock",GetLastError());
    if(info.dwFileAttributes&(FILE_ATTRIBUTE_DIRECTORY|FILE_ATTRIBUTE_REPARSE_POINT))
        throw std::runtime_error("Library mutation lock is not a regular file");
    OVERLAPPED region{};
    if(!LockFileEx(lock->file,LOCKFILE_EXCLUSIVE_LOCK|LOCKFILE_FAIL_IMMEDIATELY,0,MAXDWORD,MAXDWORD,&region)){
        const auto error=GetLastError();if(error==ERROR_LOCK_VIOLATION)return {};
        failure("Acquire library mutation lock",error);
    }
#else
    lock->file=::open(path.c_str(),O_RDWR|O_CREAT|O_CLOEXEC|O_NOFOLLOW,0600);
    if(lock->file<0)failure("Open library mutation lock",errno);
    struct stat info{};
    if(::fstat(lock->file,&info)!=0)failure("Inspect library mutation lock",errno);
    if(!S_ISREG(info.st_mode))throw std::runtime_error("Library mutation lock is not a regular file");
    while(::flock(lock->file,LOCK_EX|LOCK_NB)!=0){
        const auto error=errno;if(error==EINTR)continue;
        if(error==EWOULDBLOCK||error==EAGAIN)return {};
        failure("Acquire library mutation lock",error);
    }
#endif
    return lock;
}
}
