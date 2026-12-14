//
//  helpers.cpp
//  VoodooI2C
//
//  Created by Alexandre on 31/07/2017.
//  Copyright © 2017 Alexandre Daoud. All rights reserved.
//
//  Everything that used to live here (abs(), getMatchedName(), setOSDictionaryNumber()) was unused by this
//  driver; abs(SInt16) in particular silently replaced the standard abs() for 16-bit arguments. The file stays
//  so the Xcode project does not have to change.

#include "helpers.hpp"
