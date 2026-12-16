"""Versioned, ID-correlated JSONL over stdin/stdout for a local virtual calculator."""

from __future__ import annotations

import argparse
import json
import sys
from typing import Any

from aspem_agent.client import MAX_REQUEST_BYTES, AgentError, Calculator


def _unique_object(pairs: list[tuple[str, Any]]) -> dict[str, Any]:
    result: dict[str, Any] = {}
    for key, value in pairs:
        if key in result:
            raise ValueError("Duplicate JSON key")
        result[key] = value
    return result


def respond(calculator: Calculator, line: bytes) -> dict[str, Any]:
    request_id: int | str | None = None
    try:

        def reject_constant(value: str) -> None:
            raise ValueError(f"Non-JSON numeric constant: {value}")

        request = json.loads(
            line.decode("utf-8"), object_pairs_hook=_unique_object, parse_constant=reject_constant
        )
        if not isinstance(request, dict):
            raise AgentError("invalid_request", "Request must be an object")
        value = request.get("id")
        if type(value) not in (int, str):
            raise AgentError("invalid_request", "Request id must be an integer or string")
        request_id = value
        if not {"id", "method"} <= request.keys() <= {"id", "method", "params"}:
            raise AgentError("invalid_request", "Unknown or missing request field")
        params = request.get("params", {})
        if not isinstance(params, dict):
            raise AgentError("invalid_params", "Params must be an object")
        return {"id": request_id, "result": calculator.call(request["method"], params)}
    except (ValueError, RecursionError):
        return {"id": request_id, "error": {"code": "invalid_json", "message": "Malformed JSON"}}
    except AgentError as exc:
        error: dict[str, Any] = {"code": exc.code, "message": str(exc)}
        if exc.state is not None:
            error["state"] = exc.state
        return {"id": request_id, "error": error}


def serve(calculator: Calculator) -> None:
    # Limit bytes before JSON parsing and drain the rest of oversized lines.
    while line := sys.stdin.buffer.readline(MAX_REQUEST_BYTES + 1):
        if len(line) > MAX_REQUEST_BYTES:
            while not line.endswith(b"\n") and line:
                line = sys.stdin.buffer.readline(MAX_REQUEST_BYTES + 1)
            response = {
                "id": None,
                "error": {"code": "invalid_request", "message": "Request too long"},
            }
        else:
            response = respond(calculator, line)
        print(json.dumps(response, ensure_ascii=True, separators=(",", ":")), flush=True)


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--exe", default="aspem-cli")
    images = parser.add_mutually_exclusive_group(required=True)
    for kind in ("nand", "sram", "rom", "sb"):
        images.add_argument("--" + kind)
    parser.add_argument("--rev17818", action="store_true", help="Raw Hynix NAND preset")
    parser.add_argument("--ocrom")
    parser.add_argument("--nand-image")
    parser.add_argument("--nand-profile", default="legacy")
    parser.add_argument("--nand-format", default="normalized")
    parser.add_argument("--chip-id", type=lambda text: int(text, 0))
    parser.add_argument("--entry", type=lambda text: int(text, 0))
    parser.add_argument("--restore-state")
    parser.add_argument("--timeout", type=float, default=30)
    args = parser.parse_args()
    kind = next(kind for kind in ("nand", "sram", "rom", "sb") if getattr(args, kind) is not None)
    if args.rev17818:
        if (
            kind != "nand"
            or not args.ocrom
            or args.nand_profile != "legacy"
            or args.nand_format != "normalized"
            or args.chip_id is not None
        ):
            parser.error("--rev17818 requires --nand and --ocrom without profile overrides")
        args.nand_profile = "h27u1g8f2b-cs0"
        args.nand_format = "stmp3770-ecc4"
        args.chip_id = 0x37B00002
    try:
        with Calculator(
            getattr(args, kind),
            executable=args.exe,
            kind=kind,
            ocrom=args.ocrom,
            nand_image=args.nand_image,
            nand_profile=args.nand_profile,
            nand_format=args.nand_format,
            chip_id=args.chip_id,
            entry=args.entry,
            restore_state=args.restore_state,
            timeout=args.timeout,
        ) as calculator:
            serve(calculator)
    except (AgentError, OSError, ValueError) as exc:
        print(f"Aspem agent: {exc}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
