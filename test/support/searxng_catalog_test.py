"""Offline assertions for the maintenance-only catalog generator."""

import importlib.util
from pathlib import Path
import unittest


SCRIPT = Path(__file__).parents[2] / "scripts/update_searxng_catalog.py"


class CatalogTest(unittest.TestCase):
    def setUp(self):
        spec = importlib.util.spec_from_file_location("catalog", SCRIPT)
        self.catalog = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(self.catalog)

    def entry(self, **changes):
        entry = {"main": True, "network_type": "normal",
                 "http": {"status_code": 200, "error": None},
                 "timing": {"search": {"success_percentage": 90}},
                 "uptime": {"uptimeMonth": 99}, "tls": {"grade": "A+"}}
        entry.update(changes)
        return entry

    def test_candidates_are_not_qualified_and_aliases_are_not_counted(self):
        data = {"instances": {
            "https://a.example/": self.entry(alternativeUrls={"https://alias.example/": "alias"}),
            "https://alias.example/": self.entry(),
            "https://b.example/": self.entry(timing=None, uptime=None, tls=None),
            "http://insecure.example/": self.entry(),
            "https://localhost/": self.entry(),
            "https://127.0.0.1/": self.entry(),
            "https://user:pass@credential.example/": self.entry(),
            "https://query.example/?q=secret": self.entry(),
            "https://broken.example/": None,
            "https://failed.example/": self.entry(http={"status_code": 403}),
        }}
        rows = self.catalog.select(data, 20)
        self.assertEqual([row["origin"] for row in rows],
                         ["https://a.example/", "https://b.example/"])
        self.assertTrue(all(row["qualification"]["status"] == "candidate" for row in rows))
        self.assertIsNone(rows[1]["tls_grade"])
        self.assertIsNone(rows[1]["directory_search_success_percentage"])

    def test_identical_contacts_are_not_counted_as_independent_services(self):
        rows = self.catalog.select({"instances": {
            "https://a.example/": self.entry(contact_url="mailto:operator@example.org"),
            "https://b.example/": self.entry(contact_url="mailto:operator@example.org"),
        }}, 20)
        self.assertEqual(len(rows), 1)

    def test_rank_limit_and_metadata_validation(self):
        data = {"instances": {
            "https://a.example/": self.entry(timing={"search": {"success_percentage": 10}}),
            "https://b.example/": self.entry(),
        }}
        self.assertEqual(self.catalog.select(data, 1)[0]["origin"], "https://b.example/")
        for malformed in ([], {}, {"instances": []}):
            with self.assertRaises(ValueError):
                self.catalog.select(malformed, 20)

    def test_regeneration_preserves_dated_rejection(self):
        rows = self.catalog.select({"instances": {"https://a.example/": self.entry()}}, 20)
        rejected = {"status": "rejected", "checked_at": "2026-12-07T20:00:00Z", "http_status": 429}
        self.catalog.retain_qualification(rows, {"instances": [{"origin": "https://a.example/",
                                                                "qualification": rejected}]})
        self.assertEqual(rows[0]["qualification"], rejected)


if __name__ == "__main__":
    unittest.main()
