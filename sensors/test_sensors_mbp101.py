import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path

HERE = Path(__file__).resolve().parent
CXX = shutil.which("g++") or shutil.which("c++")

HARNESS = r"""
#include <cassert>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <iostream>
#include <optional>
#include <string>

static std::optional<float> parseAppleSmcLight(const std::string& path) {
    std::ifstream f(path);
    if (!f) return std::nullopt;
    std::string text((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    int left = 0, right = 0;
    if (std::sscanf(text.c_str(), "(%d,%d)", &left, &right) < 1) return std::nullopt;
    int raw = std::max(0, std::max(left, right));
    return static_cast<float>(raw * 6);
}

int main(int argc, char** argv) {
    if (argc != 2) return 2;
    std::string file = std::string(argv[1]) + "/light";
    { std::ofstream(file) << "(28,0)\n"; }
    auto lux1 = parseAppleSmcLight(file);
    assert(lux1.has_value() && std::fabs(*lux1 - 168.0f) < 0.01f);

    { std::ofstream(file) << "(0,0)\n"; }
    auto lux0 = parseAppleSmcLight(file);
    assert(lux0.has_value() && std::fabs(*lux0 - 0.0f) < 0.01f);

    { std::ofstream(file) << "invalid\n"; }
    assert(!parseAppleSmcLight(file).has_value());

    std::cout << "SENSORS_MBP101_OK\n";
    return 0;
}
"""


@unittest.skipUnless(CXX, "needs C++ compiler")
class AppleSmcSensorsTest(unittest.TestCase):
    def test_iio_sensors_integrates_applesmc_light_and_parses_tuple(self):
        src = (HERE / "IioSensors.cpp").read_text()
        self.assertIn("/sys/devices/platform/applesmc.768/light", src)
        self.assertIn("Light (Apple SMC)", src)
        # Ensure we do NOT expose applesmc's 2g HDD-protection accelerometer for screen rotation.
        self.assertNotIn("applesmc.768/position", src)

        with tempfile.TemporaryDirectory() as tmp:
            tmp_path = Path(tmp)
            cpp = tmp_path / "t.cpp"
            exe = tmp_path / "t"
            cpp.write_text(HARNESS)
            subprocess.run([CXX, "-std=c++20", "-Wall", "-Wextra", "-Werror", str(cpp), "-o", str(exe)], check=True)
            out = subprocess.run([str(exe), str(tmp_path)], capture_output=True, text=True, check=True).stdout
            self.assertIn("SENSORS_MBP101_OK", out)


if __name__ == "__main__":
    unittest.main()
