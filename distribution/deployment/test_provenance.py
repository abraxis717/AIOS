import hashlib
import json
import tempfile
import unittest

from pathlib import Path

from provenance import verify_provenance


class ProvenanceTests(unittest.TestCase):

    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.addCleanup(self.temp.cleanup)

        self.root = Path(self.temp.name)
        self.commit = "a" * 40

        self.data = {
            "profile": "desktop",
            "source": {
                "commit": self.commit,
                "state": "committed",
                "tree": "b" * 40,
                "archive_sha256": "c" * 64,
            },
        }

        self.publish()

    def publish(self):
        metadata = self.root / "build.json"

        metadata.write_text(
            json.dumps(self.data)
        )

        digest = hashlib.sha256(
            metadata.read_bytes()
        ).hexdigest()

        (self.root / "SHA256SUMS").write_text(
            f"{digest}  build.json\n"
        )

    def test_valid(self):
        source = verify_provenance(
            self.root, self.commit
        )

        self.assertEqual(
            source["commit"], self.commit
        )

    def test_wrong_commit(self):
        with self.assertRaises(RuntimeError):
            verify_provenance(
                self.root, "d" * 40
            )

    def test_dirty_source(self):
        self.data["source"]["state"] = "dirty"
        self.publish()

        with self.assertRaises(RuntimeError):
            verify_provenance(
                self.root, self.commit
            )

    def test_wrong_profile(self):
        self.data["profile"] = "core"
        self.publish()

        with self.assertRaises(RuntimeError):
            verify_provenance(
                self.root, self.commit
            )

    def test_metadata_tampering(self):
        (self.root / "build.json").write_text("{}")

        with self.assertRaises(RuntimeError):
            verify_provenance(
                self.root, self.commit
            )

    def test_missing_tree(self):
        del self.data["source"]["tree"]
        self.publish()

        with self.assertRaises(RuntimeError):
            verify_provenance(
                self.root, self.commit
            )

    def test_invalid_archive_digest(self):
        self.data["source"]["archive_sha256"] = "bad"
        self.publish()

        with self.assertRaises(RuntimeError):
            verify_provenance(
                self.root, self.commit
            )


if __name__ == "__main__":
    unittest.main()
