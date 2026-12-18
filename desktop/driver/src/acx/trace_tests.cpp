#include "trace.h"
#include <stdexcept>
#include <iostream>
void need(bool v){if(!v)throw std::runtime_error("trace contract");}
int main(){
 AcxTraceBuffer b;auto first=b.reset();AcxTraceRecord r{};r.packet=123;r.sample[31]=0xab;
 for(unsigned i=0;i<100;++i)b.add(first,r);
 need(b.snapshot.count==64&&b.snapshot.omitted==36&&b.snapshot.records[63].sample[31]==0xab);
 auto second=b.reset();b.add(first,r);need(b.snapshot.count==0&&b.snapshot.records[63].sample[31]==0);
 b.add(second,r);need(b.snapshot.count==1&&b.snapshot.records[0].packet==123&&second==first+1);
 std::cout<<"PASS bounded trace capacity, epoch and purge\n";
}
