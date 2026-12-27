import unittest

from linux_adapter import discover_from_tree


def fixture(
    transport="usb",
    mount=None,
    read_only=False,
    serial="TEST-001",
):
    return {
        "blockdevices": [{
            "path": "/dev/sdz",
            "kname": "sdz",
            "type": "disk",
            "size": 5000000000,
            "model": "Fixture USB SSD",
            "serial": serial,
            "tran": transport,
            "ro": read_only,
            "log-sec": 512,
            "mountpoints": [],
            "children": [{
                "path": "/dev/sdz1",
                "kname": "sdz1",
                "type": "part",
                "ro": False,
                "mountpoints": [mount],
            }],
        }],
    }


class DiscoveryTests(unittest.TestCase):
    def discover(self, tree, swaps=None, holders=None):
        return discover_from_tree(
            tree,
            swaps or set(),
            holders or (lambda name: False),
        )[0]

    def test_external_unmounted(self):
        self.assertTrue(
            self.discover(fixture())["eligible"]
        )

    def test_internal(self):
        self.assertFalse(
            self.discover(
                fixture(transport="sata")
            )["eligible"]
        )

    def test_mounted_root(self):
        self.assertFalse(
            self.discover(fixture(mount="/"))["eligible"]
        )

    def test_mounted_workspace(self):
        self.assertFalse(
            self.discover(
                fixture(mount="/mnt/aios-data")
            )["eligible"]
        )

    def test_read_only(self):
        self.assertFalse(
            self.discover(
                fixture(read_only=True)
            )["eligible"]
        )

    def test_missing_serial(self):
        self.assertFalse(
            self.discover(
                fixture(serial="")
            )["eligible"]
        )

    def test_active_swap(self):
        self.assertFalse(
            self.discover(
                fixture(), swaps={"/dev/sdz1"}
            )["eligible"]
        )

    def test_active_holder(self):
        self.assertFalse(
            self.discover(
                fixture(),
                holders=lambda name: name == "sdz1",
            )["eligible"]
        )

    def test_complex_topology(self):
        tree = fixture()

        tree["blockdevices"][0]["children"][0]["type"] = "crypt"

        self.assertFalse(
            self.discover(tree)["eligible"]
        )


if __name__ == "__main__":
    unittest.main()
