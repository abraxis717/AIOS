import unittest

from transaction import (
    STAGES,
    Transaction,
    TransactionError,
)


class FixtureAdapter:
    def __init__(
        self,
        failure=None,
        cleanup_failure=False,
    ):
        self.failure = failure
        self.cleanup_failure = cleanup_failure
        self.calls = []
        self.releases = 0

    def step(self, stage):
        self.calls.append(stage)

        if self.failure == stage:
            raise RuntimeError(
                f"Injected failure: {stage}"
            )

    def preflight(self, plan, phrase):
        self.step("PREFLIGHT")

    def acquire(self):
        self.step("ACQUIRE")

    def publish(self):
        self.step("PUBLISH")

    def synchronize(self):
        self.step("SYNCHRONIZE")

    def provision(self):
        self.step("PROVISION")

    def verify(self):
        self.step("VERIFY")

    def release(self):
        self.releases += 1
        self.calls.append("RELEASE")

        if self.cleanup_failure:
            raise RuntimeError(
                "Injected cleanup failure"
            )


class TransactionTests(unittest.TestCase):

    def transaction(self, adapter):
        return Transaction(
            adapter,
            emit=lambda message: None,
        )

    def test_complete_order(self):
        adapter = FixtureAdapter()

        result = self.transaction(
            adapter
        ).execute({}, "fixture")

        self.assertEqual(
            adapter.calls,
            list(STAGES) + ["RELEASE"],
        )

        self.assertEqual(
            result["status"], "PASS"
        )

        self.assertEqual(adapter.releases, 1)

    def test_failure_at_every_stage(self):
        for index, stage in enumerate(STAGES):
            with self.subTest(stage=stage):
                adapter = FixtureAdapter(
                    failure=stage
                )

                with self.assertRaises(
                    TransactionError
                ) as caught:
                    self.transaction(
                        adapter
                    ).execute({}, "fixture")

                result = caught.exception.receipt

                self.assertEqual(
                    result["failed_stage"],
                    stage,
                )

                self.assertEqual(
                    adapter.calls,
                    list(STAGES[:index + 1])
                    + ["RELEASE"],
                )

                self.assertEqual(
                    adapter.releases, 1
                )

                self.assertEqual(
                    result["destructive_started"],
                    index >= 2,
                )

    def test_cleanup_failure(self):
        adapter = FixtureAdapter(
            cleanup_failure=True
        )

        with self.assertRaises(
            TransactionError
        ) as caught:
            self.transaction(
                adapter
            ).execute({}, "fixture")

        self.assertEqual(
            caught.exception.receipt[
                "failed_stage"
            ],
            "RELEASE",
        )

    def test_preserve_original_failure(self):
        adapter = FixtureAdapter(
            failure="PUBLISH",
            cleanup_failure=True,
        )

        with self.assertRaises(
            TransactionError
        ) as caught:
            self.transaction(
                adapter
            ).execute({}, "fixture")

        receipt = caught.exception.receipt

        self.assertEqual(
            receipt["failed_stage"],
            "PUBLISH",
        )

        self.assertIsNotNone(
            receipt["cleanup_error"]
        )

    def test_replay_refusal(self):
        adapter = FixtureAdapter()
        transaction = self.transaction(adapter)

        transaction.execute({}, "fixture")

        with self.assertRaises(RuntimeError):
            transaction.execute({}, "fixture")

        self.assertEqual(adapter.releases, 1)

    def test_interrupt_cleanup(self):
        adapter = FixtureAdapter()

        def interrupt():
            raise KeyboardInterrupt()

        adapter.publish = interrupt

        with self.assertRaises(
            KeyboardInterrupt
        ):
            self.transaction(
                adapter
            ).execute({}, "fixture")

        self.assertEqual(adapter.releases, 1)

    def test_no_completion_after_failure(self):
        adapter = FixtureAdapter(
            failure="PROVISION"
        )

        with self.assertRaises(
            TransactionError
        ) as caught:
            self.transaction(
                adapter
            ).execute({}, "fixture")

        events = caught.exception.receipt[
            "events"
        ]

        self.assertNotIn(
            "VERIFY",
            [event["stage"] for event in events],
        )

        self.assertEqual(
            events[-1]["status"], "HOLD"
        )


if __name__ == "__main__":
    unittest.main()
