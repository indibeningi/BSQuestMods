#include "library_lock.hpp"
#include <iostream>
#include <stdexcept>
#include <string>

int main(int argc,char** argv){
    try{
        if(argc!=3)throw std::runtime_error("mode and path required");
        auto lease=qls::tryLibraryMutation(argv[2]);if(!lease)return 42;
        const std::string mode=argv[1];
        if(mode=="hold"){std::cout<<"HELD"<<std::endl;std::cin.get();}
        else if(mode=="same-process"){
            if(qls::tryLibraryMutation(argv[2]))throw std::runtime_error("Second handle acquired occupied lock");
            lease.reset();
            if(!qls::tryLibraryMutation(argv[2]))throw std::runtime_error("Lock survived normal release");
        }else if(mode!="probe")throw std::runtime_error("Unknown mode");
        return 0;
    }catch(const std::exception& e){std::cerr<<e.what()<<std::endl;return 1;}
}
