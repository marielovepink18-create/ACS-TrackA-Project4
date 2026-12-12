// Negative control for ThreadSanitizer: two threads touch DIFFERENT stripes of BuggyCountHT.
// TSan must report a data race on count_ (hashtable.hpp, BuggyCountHT). Linux/WSL only (MinGW has no TSan).
#include "../src/hashtable.hpp"
#include <thread>
using namespace a4;
int main(){ BuggyCountHT h(1024,64); std::thread a([&]{for(int i=0;i<20000;i++){h.insert(i*2,make_value(i*2,0));h.erase(i*2);}}); std::thread b([&]{for(int i=0;i<20000;i++){h.insert(i*2+1,make_value(i*2+1,0));h.erase(i*2+1);}}); a.join(); b.join(); return 0;}
