"""Host-independent AIOS deployment transaction lifecycle."""

from dataclasses import dataclass, field
from typing import Protocol
import time


STAGES = (
    "PREFLIGHT",
    "ACQUIRE",
    "PUBLISH",
    "SYNCHRONIZE",
    "PROVISION",
    "VERIFY",
)


class TransactionError(RuntimeError):
    def __init__(self, receipt):
        self.receipt = receipt

        super().__init__(
            f"Deployment failed at "
            f"{receipt['failed_stage']}: "
            f"{receipt['error']}"
        )


class DeploymentAdapter(Protocol):
    def preflight(self, plan, phrase): ...
    def acquire(self): ...
    def publish(self): ...
    def synchronize(self): ...
    def provision(self): ...
    def verify(self): ...
    def release(self): ...


@dataclass
class Transaction:
    adapter: DeploymentAdapter
    emit: object = print
    events: list = field(default_factory=list)
    started: bool = False
    destructive_started: bool = False

    def event(self, stage, status):
        record = {
            "stage": stage,
            "status": status,
            "monotonic_ns": time.monotonic_ns(),
        }

        self.events.append(record)

        self.emit(f"STAGE={stage} STATUS={status}")

    def execute(self, plan, phrase):
        if self.started:
            raise RuntimeError(
                "Transaction cannot be replayed"
            )

        self.started = True

        start = time.monotonic()

        failed_stage = None
        error = None
        cleanup_error = None
        interrupted = None

        operations = (
            (
                "PREFLIGHT",
                lambda: self.adapter.preflight(
                    plan, phrase
                ),
            ),
            ("ACQUIRE", self.adapter.acquire),
            ("PUBLISH", self.adapter.publish),
            (
                "SYNCHRONIZE",
                self.adapter.synchronize,
            ),
            ("PROVISION", self.adapter.provision),
            ("VERIFY", self.adapter.verify),
        )

        stage = "PREFLIGHT"

        try:
            for stage, operation in operations:
                self.event(stage, "BEGIN")

                if stage == "PUBLISH":
                    self.destructive_started = True

                operation()

                self.event(stage, "PASS")

        except BaseException as exc:
            failed_stage = stage
            error = str(exc)

            if not isinstance(exc, Exception):
                interrupted = exc

            self.event(stage, "FAIL")

        finally:
            try:
                self.event("RELEASE", "BEGIN")

                self.adapter.release()

                self.event("RELEASE", "PASS")

            except BaseException as exc:
                cleanup_error = str(exc)

                self.event("RELEASE", "FAIL")

                if failed_stage is None:
                    failed_stage = "RELEASE"
                    error = cleanup_error

                if not isinstance(exc, Exception):
                    interrupted = exc

        passed = failed_stage is None

        receipt = {
            "status": "PASS" if passed else "HOLD",
            "failed_stage": failed_stage,
            "error": error,
            "cleanup_error": cleanup_error,
            "destructive_started":
                self.destructive_started,
            "target_may_be_modified":
                self.destructive_started,
            "elapsed_seconds": round(
                time.monotonic() - start, 6
            ),
            "events": list(self.events),
        }

        self.event(
            "COMPLETE",
            "PASS" if passed else "HOLD",
        )

        receipt["events"] = list(self.events)

        if interrupted is not None:
            raise interrupted

        if not passed:
            raise TransactionError(receipt)

        return receipt
