#include "requirements.h"
#include <cassert>
#include <iostream>
using namespace mwb;
int main() {
    json spec={{"mode","custom"},{"required_devices",json::array({"mpu6050"})}};
    std::map<std::string,std::string> files={{"mpu6050.cpp","void mpu6050_begin(void) { Wire.begin(); }"},{"main.ino","void setup(){mpu6050_begin();} void loop(){}"}};
    assert(check_requested_code(spec,files,false).empty());
    files["mpu6050.cpp"]="void mpu6050_begin(void) { /* TODO: implement */ }";
    assert(!check_requested_code(spec,files,false).empty());
    files["mpu6050.cpp"]="void mpu6050_begin(void) { HAL_Init(); }";
    assert(!check_requested_code(spec,files,true).empty());
    files["mpu6050.cpp"]="void mpu6050_begin(void) { RCC_APB2PeriphClockCmd(1,1); }";
    assert(check_requested_code(spec,files,true).empty());
    spec["required_devices"]=json::array({"HC-SR04"});
    files={{"hc_sr04.c","void HC_SR04_Init(void) { RCC_APB2PeriphClockCmd(1,1); }"}};
    assert(check_requested_code(spec,files,true).empty());
    std::cout << "PASS actual C++ drivers, incomplete implementation and framework checks\n";
}
