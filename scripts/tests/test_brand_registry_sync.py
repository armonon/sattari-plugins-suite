import sys
from pathlib import Path
import unittest

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "scripts"))
from check_brand_registry_sync import WEB_DETAIL_ID


class WebDetailIdentifierTests(unittest.TestCase):
    def test_mixed_javascript_and_json_keys_are_recognized(self):
        source = '{id: "scope"}, {"id": "mix"}, {id : "royal-chain"}'
        self.assertEqual(WEB_DETAIL_ID.findall(source), ["scope", "mix", "royal-chain"])

    def test_other_identifiers_do_not_satisfy_product_coverage(self):
        source = '{grid: "mix", productid: "royal-chain", "otherid": "song-key"}'
        self.assertEqual(WEB_DETAIL_ID.findall(source), [])


if __name__ == "__main__":
    unittest.main()
