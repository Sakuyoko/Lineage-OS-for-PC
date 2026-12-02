import unittest
from pathlib import Path

from kconfig import find_unmet, merge, parse_config, read, render, signing_fragment

HERE = Path(__file__).resolve().parent


class ParseConfigTest(unittest.TestCase):
    def test_reads_values_and_unset_options(self):
        text = '# comment\nCONFIG_A=y\nCONFIG_B=m\nCONFIG_C="x y"\nCONFIG_D=16\n# CONFIG_E is not set\n\n'
        self.assertEqual(parse_config(text),
                         {'CONFIG_A': 'y', 'CONFIG_B': 'm', 'CONFIG_C': '"x y"', 'CONFIG_D': '16', 'CONFIG_E': None})


class MergeTest(unittest.TestCase):
    def test_later_fragments_win(self):
        base = {'CONFIG_A': 'm', 'CONFIG_B': 'y'}
        self.assertEqual(merge(base, {'CONFIG_A': 'y'}, {'CONFIG_B': None}),
                         {'CONFIG_A': 'y', 'CONFIG_B': None})

    def test_render_round_trips(self):
        config = {'CONFIG_A': 'y', 'CONFIG_E': None}
        self.assertEqual(parse_config(render(config)), config)


class FindUnmetTest(unittest.TestCase):
    # Android's android-base.config: what the kernel must have built in, and what it must not have.
    def test_builtin_requirement_is_not_met_by_a_module(self):
        self.assertEqual(find_unmet({'CONFIG_A': 'y'}, {'CONFIG_A': 'm'}), [('CONFIG_A', 'y', 'm')])

    def test_missing_option_does_not_meet_a_requirement(self):
        self.assertEqual(find_unmet({'CONFIG_A': 'y'}, {}), [('CONFIG_A', 'y', None)])

    def test_unset_requirement_is_met_when_absent_or_unset(self):
        self.assertEqual(find_unmet({'CONFIG_X': None, 'CONFIG_Y': None}, {'CONFIG_Y': None}), [])
        self.assertEqual(find_unmet({'CONFIG_X': None}, {'CONFIG_X': 'y'}), [('CONFIG_X', None, 'y')])

    def test_options_only_in_the_android_common_kernel_are_ignored(self):
        # ASHMEM, UID_SYS_STATS and the like do not exist upstream; a mainline kernel cannot have them.
        self.assertEqual(find_unmet({'CONFIG_ASHMEM': 'y', 'CONFIG_A': 'y'}, {}, ignored={'CONFIG_ASHMEM'}),
                         [('CONFIG_A', 'y', None)])

    def test_values_must_match(self):
        self.assertEqual(find_unmet({'CONFIG_A': 'y', 'CONFIG_N': '4'}, {'CONFIG_A': 'y', 'CONFIG_N': '4'}), [])


class ModuleSigningTest(unittest.TestCase):
    # With Secure Boot on, IMA's architecture policy makes the kernel refuse unsigned modules
    # (module.sig_enforce=Y), and Android's ueventd loads every driver as a module.
    def test_modules_are_signed_at_install_and_unsigned_ones_still_load_without_secure_boot(self):
        pc = read(HERE / 'pc.config')
        self.assertEqual(pc['CONFIG_MODULE_SIG'], 'y')
        self.assertEqual(pc['CONFIG_MODULE_SIG_ALL'], 'y')
        self.assertIsNone(pc['CONFIG_MODULE_SIG_FORCE'])

    def test_the_signing_key_comes_from_the_builders_key_directory(self):
        self.assertNotIn('CONFIG_MODULE_SIG_KEY', read(HERE / 'pc.config'))
        self.assertEqual(signing_fragment('/keys/pc-secureboot.pem'),
                         {'CONFIG_MODULE_SIG_KEY': '"/keys/pc-secureboot.pem"'})


class MacBookPro101ConfigTest(unittest.TestCase):
    """MacBookPro10,1 (Early 2013 15-inch Retina) kernel drivers and patches."""

    def test_macbook_pro_10_1_drivers_are_enabled(self):
        pc = read(HERE / 'pc.config')
        expected = {
            # Broadcom BCM4331 (14e4:4331) HT-PHY Wi-Fi over BCMA
            'CONFIG_BCMA': 'm',
            'CONFIG_BCMA_HOST_PCI': 'y',
            'CONFIG_SSB': 'm',
            'CONFIG_B43': 'm',
            'CONFIG_B43_BCMA': 'y',
            'CONFIG_B43_PHY_HT': 'y',
            'CONFIG_B43_PHY_N': 'y',
            'CONFIG_CORDIC': 'm',
            # Dual GPU mux + vgaswitcheroo (Intel HD 4000 + NVIDIA GT 650M)
            'CONFIG_APPLE_GMUX': 'm',
            'CONFIG_VGA_SWITCHEROO': 'y',
            'CONFIG_DRM_I915': 'm',
            'CONFIG_DRM_NOUVEAU': 'm',
            # Apple SMC, backlight, keyboard, bcm5974 trackpad, CS4206 audio, FaceTime HD UVC, BT USB
            'CONFIG_SENSORS_APPLESMC': 'm',
            'CONFIG_APPLE_PROPERTIES': 'y',
            'CONFIG_HID_APPLE': 'm',
            'CONFIG_MOUSE_BCM5974': 'm',
            'CONFIG_SND_HDA_CODEC_CS420X': 'm',
            'CONFIG_USB_VIDEO_CLASS': 'm',
            'CONFIG_BT_HCIBTUSB': 'm',
        }
        for key, value in expected.items():
            self.assertEqual(pc.get(key), value, f'{key} expected {value}, got {pc.get(key)}')

    def test_applesmc_charge_limit_patch_is_present(self):
        patch = HERE / 'patches/0009-hwmon-applesmc-charge-limit-through-BCLM.patch'
        self.assertTrue(patch.is_file())
        text = patch.read_text()
        self.assertIn('POWER_SUPPLY_PROP_CHARGE_CONTROL_END_THRESHOLD', text)
        self.assertIn('"BCLM"', text)
        self.assertIn('power_supply_register_extension', text)


if __name__ == '__main__':
    unittest.main()
