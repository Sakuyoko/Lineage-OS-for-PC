/*
 * Copyright (C) 2026 The LineageOS Project
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 *      http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 */

#pragma once

#include <functional>
#include <memory>
#include <vector>

#include "Sensor.h"

namespace aidl::android::hardware::sensors {

/**
 * The sensors of the PC's IIO devices (/sys/bus/iio/devices), found by their channels rather than
 * their names or indexes, which change from one PC to the next: an accelerometer for every device
 * with in_accel_{x,y,z}_raw, a light sensor for every device with in_illuminance_{input,raw}. A PC
 * without them gets an empty list.
 */
std::vector<std::shared_ptr<Sensor>> makeIioSensors(const std::function<int32_t()>& nextHandle,
                                                    ISensorsEventCallback* callback);

}  // namespace aidl::android::hardware::sensors
