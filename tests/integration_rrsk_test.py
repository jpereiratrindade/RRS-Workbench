#!/usr/bin/env python3
"""End-to-end integration tests between RRS-Workbench (rrsw) and real RRS-K (rrsk)."""

from __future__ import annotations

import argparse
import hashlib
import http.server
import json
import os
import socket
import subprocess
import sys
import tempfile
import threading
import time
import urllib.error
import urllib.request


def free_port() -> int:
    with socket.socket(socket.AF_INET, socket.SOCK_STREAM) as s:
        s.bind(("127.0.0.1", 0))
        return int(s.getsockname()[1])


def http_json(url: str, method: str = "GET", payload: dict | None = None) -> tuple[int, dict]:
    data = None
    headers = {"Accept": "application/json"}
    if payload is not None:
        data = json.dumps(payload).encode("utf-8")
        headers["Content-Type"] = "application/json"
    req = urllib.request.Request(url, data=data, headers=headers, method=method)
    try:
        with urllib.request.urlopen(req, timeout=5) as resp:
            raw = resp.read().decode("utf-8")
            return resp.status, json.loads(raw)
    except urllib.error.HTTPError as err:
        raw = err.read().decode("utf-8")
        return err.code, json.loads(raw) if raw else {}


def wait_ready(url: str, proc: subprocess.Popen, name: str) -> None:
    deadline = time.monotonic() + 8.0
    while time.monotonic() < deadline:
        if proc.poll() is not None:
            raise RuntimeError(f"{name} exited prematurely with code {proc.returncode}")
        try:
            status, _ = http_json(url)
            if status == 200:
                return
        except Exception:
            time.sleep(0.05)
    raise TimeoutError(f"Timed out waiting for {name} at {url}")


def run_rrsk(rrsk_bin: str, args: list[str]) -> dict:
    out = subprocess.check_output([rrsk_bin, *args], text=True)
    return json.loads(out)


def stop_proc(proc: subprocess.Popen | None) -> None:
    if proc is None or proc.poll() is not None:
        return
    proc.terminate()
    try:
        proc.wait(timeout=5)
    except subprocess.TimeoutExpired:
        proc.kill()
        proc.wait(timeout=5)


def populate_store(rrsk_bin: str, store_path: str) -> tuple[str, str]:
    prov = [
        "--method", "integration_test",
        "--elaborated-by", "rrsw-ci",
        "--authorized-by", "rrsw-ci",
        "--timestamp", "2026-12-02T10:00:00Z",
    ]
    run_rrsk(rrsk_bin, ["init", "--store", store_path])

    # Space A
    run_rrsk(rrsk_bin, ["create-space", "--store", store_path, "--space", "sp_a", *prov])
    run_rrsk(rrsk_bin, [
        "register-materiality", "--store", store_path, "--space", "sp_a",
        "--id", "mat_1", "--kind", "document", "--locator", "file:///tmp/doc1.txt",
        "--digest", "a" * 64, *prov,
    ])
    run_rrsk(rrsk_bin, [
        "constitute-identity", "--store", store_path, "--space", "sp_a",
        "--id", "id_1", "--materialities", "mat_1", *prov,
    ])
    run_rrsk(rrsk_bin, [
        "characterize", "--store", store_path, "--space", "sp_a",
        "--target", "id_1", "--dimension", "nome", "--value", "Nascente Alpha",
        "--materialities", "mat_1", *prov,
    ])
    run_rrsk(rrsk_bin, [
        "constitute-identity", "--store", store_path, "--space", "sp_a",
        "--id", "id_2", "--materialities", "mat_1", *prov,
    ])
    run_rrsk(rrsk_bin, [
        "relate", "--store", store_path, "--space", "sp_a",
        "--id", "rel_1", "--kind", "alimenta", "--source", "id_1", "--target", "id_2",
        "--materialities", "mat_1", *prov,
    ])

    # Space B
    run_rrsk(rrsk_bin, ["create-space", "--store", store_path, "--space", "sp_b", *prov])
    run_rrsk(rrsk_bin, [
        "register-materiality", "--store", store_path, "--space", "sp_b",
        "--id", "mat_2", "--kind", "document", "--locator", "file:///tmp/doc2.txt",
        "--digest", "b" * 64, *prov,
    ])
    run_rrsk(rrsk_bin, [
        "constitute-identity", "--store", store_path, "--space", "sp_b",
        "--id", "id_3", "--materialities", "mat_2", *prov,
    ])

    spaces = run_rrsk(rrsk_bin, ["list-spaces", "--store", store_path])["result"]["spaces"]
    heads = {s["space_id"]: s["head_state_id"] for s in spaces}

    # Composed Space AB + correspondence
    run_rrsk(rrsk_bin, [
        "compose", "--store", store_path, "--space", "sp_ab",
        "--constituents", f"{heads['sp_a']},{heads['sp_b']}", *prov,
    ])
    comp_res = run_rrsk(rrsk_bin, [
        "correspond", "--store", store_path, "--space", "sp_ab",
        "--id", "corr_1", "--kind", "equivalencia",
        "--left-state", heads["sp_a"], "--left-resource", "id_1",
        "--right-state", heads["sp_b"], "--right-resource", "id_3",
        "--materialities", "mat_1,mat_2", *prov,
    ])
    return heads["sp_a"], comp_res["result"]["resulting_state_id"]


class ForeignHealthHandler(http.server.BaseHTTPRequestHandler):
    def do_GET(self) -> None:
        body = json.dumps({"ok": True, "service": "not-rrsk"}).encode("utf-8")
        self.send_response(200)
        self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)

    def log_message(self, format: str, *args: object) -> None:
        return


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--rrsw", required=True)
    parser.add_argument("--rrsk", required=True)
    args = parser.parse_args()

    procs: list[subprocess.Popen] = []
    foreign_srv: http.server.ThreadingHTTPServer | None = None

    try:
        with tempfile.TemporaryDirectory() as td:
            store_ok = os.path.join(td, "store_ok.json")
            store_bad = os.path.join(td, "store_bad.json")
            store_empty = os.path.join(td, "store_empty.json")

            sp_a_head, sp_ab_head = populate_store(args.rrsk, store_ok)
            run_rrsk(args.rrsk, ["init", "--store", store_empty])

            # Create corrupted store copy by altering state_digest in states
            with open(store_ok, "r", encoding="utf-8") as f:
                corrupt_data = json.load(f)
            orig_digest = corrupt_data["states"][sp_a_head]["state_digest"]
            flipped = ("0" if orig_digest[0] != "0" else "1") + orig_digest[1:]
            corrupt_data["states"][sp_a_head]["state_digest"] = flipped
            with open(store_bad, "w", encoding="utf-8") as f:
                json.dump(corrupt_data, f)

            port_rrsk_ok = free_port()
            port_rrsk_bad = free_port()
            port_rrsk_empty = free_port()
            port_rrsw_ro = free_port()
            port_rrsw_imp = free_port()
            port_dead = free_port()

            foreign_srv = http.server.ThreadingHTTPServer(("127.0.0.1", 0), ForeignHealthHandler)
            port_foreign = foreign_srv.server_address[1]
            threading.Thread(target=foreign_srv.serve_forever, daemon=True).start()

            p_rrsk_ok = subprocess.Popen(
                [args.rrsk, "serve", "--store", store_ok, "--host", "127.0.0.1", "--port", str(port_rrsk_ok)],
                stdout=subprocess.PIPE, stderr=subprocess.PIPE,
            )
            procs.append(p_rrsk_ok)
            wait_ready(f"http://127.0.0.1:{port_rrsk_ok}/health", p_rrsk_ok, "rrsk-ok")

            p_rrsk_bad = subprocess.Popen(
                [args.rrsk, "serve", "--store", store_bad, "--host", "127.0.0.1", "--port", str(port_rrsk_bad)],
                stdout=subprocess.PIPE, stderr=subprocess.PIPE,
            )
            procs.append(p_rrsk_bad)
            wait_ready(f"http://127.0.0.1:{port_rrsk_bad}/health", p_rrsk_bad, "rrsk-bad")

            p_rrsk_empty = subprocess.Popen(
                [args.rrsk, "serve", "--store", store_empty, "--host", "127.0.0.1", "--port", str(port_rrsk_empty)],
                stdout=subprocess.PIPE, stderr=subprocess.PIPE,
            )
            procs.append(p_rrsk_empty)
            wait_ready(f"http://127.0.0.1:{port_rrsk_empty}/health", p_rrsk_empty, "rrsk-empty")

            p_rrsw_ro = subprocess.Popen(
                [
                    args.rrsw, "--host", "127.0.0.1", "--port", str(port_rrsw_ro),
                    "--upstream", f"http://127.0.0.1:{port_rrsk_ok}",
                ],
                stdout=subprocess.PIPE, stderr=subprocess.PIPE,
            )
            procs.append(p_rrsw_ro)
            wait_ready(f"http://127.0.0.1:{port_rrsw_ro}/workbench/info", p_rrsw_ro, "rrsw-ro")

            base_ro = f"http://127.0.0.1:{port_rrsw_ro}"

            # 1) Strict read-only mode & read endpoints against real RRS-K
            st, info = http_json(f"{base_ro}/workbench/info")
            assert st == 200 and info["mode"] == "read-only" and info["allow_import"] is False, info

            st, health = http_json(f"{base_ro}/api/health")
            assert st == 200 and health["contract"] == "rrsk/0.1" and health["ok"] is True, health

            st, spaces = http_json(f"{base_ro}/api/v0.1/spaces")
            assert st == 200 and len(spaces["result"]["spaces"]) == 3, spaces

            st, sp_ab = http_json(f"{base_ro}/api/v0.1/spaces/sp_ab")
            assert st == 200 and sp_ab["result"]["state_id"] == sp_ab_head, sp_ab

            st, traj = http_json(f"{base_ro}/api/v0.1/spaces/sp_a/trajectory")
            assert st == 200 and len(traj["result"]["trajectory"]) >= 5, traj

            st, prov = http_json(f"{base_ro}/api/v0.1/states/{sp_a_head}/provenance/id_1")
            assert st == 200 and len(prov["result"]["resolved_materialities"]) == 1, prov

            st, proj = http_json(f"{base_ro}/api/v0.1/states/{sp_ab_head}/constituents/sp_a")
            assert st == 200 and "id_1" in proj["result"]["resource_ids"], proj

            st, ver_ok = http_json(f"{base_ro}/api/v0.1/verify")
            assert st == 200 and ver_ok["ok"] is True, ver_ok

            st, bundle_res = http_json(f"{base_ro}/api/v0.1/spaces/sp_a/bundle")
            assert st == 200 and bundle_res["result"]["root_space_id"] == "sp_a", bundle_res
            exported_bundle = bundle_res["result"]

            # 2) Import must be blocked (405) in strict read-only mode
            st, imp_blocked = http_json(
                f"{base_ro}/api/v0.1/bundles/import",
                method="POST",
                payload={"bundle": exported_bundle},
            )
            assert st == 405 and imp_blocked["error"]["code"] == "READ_ONLY_MODE", (st, imp_blocked)

            # 3) Upstream switch validation: dead -> 502, non-RRS-K -> 422, keeping original upstream
            st, dead_sw = http_json(
                f"{base_ro}/workbench/upstream",
                method="POST",
                payload={"upstream": f"http://127.0.0.1:{port_dead}"},
            )
            assert st == 502 and dead_sw["error"]["code"] == "UPSTREAM_UNREACHABLE", (st, dead_sw)

            st, foreign_sw = http_json(
                f"{base_ro}/workbench/upstream",
                method="POST",
                payload={"upstream": f"http://127.0.0.1:{port_foreign}"},
            )
            assert st == 422 and foreign_sw["error"]["code"] == "INCOMPATIBLE_UPSTREAM", (st, foreign_sw)

            st, info_after_fail = http_json(f"{base_ro}/workbench/info")
            assert info_after_fail["upstream_url"] == f"http://127.0.0.1:{port_rrsk_ok}", info_after_fail

            # 4) Switch to corrupted RRS-K store and observe structured HTTP 422 from /api/v0.1/verify
            st, bad_sw = http_json(
                f"{base_ro}/workbench/upstream",
                method="POST",
                payload={"upstream": f"http://127.0.0.1:{port_rrsk_bad}"},
            )
            assert st == 200 and bad_sw["upstream_url"] == f"http://127.0.0.1:{port_rrsk_bad}", bad_sw

            st, ver_bad = http_json(f"{base_ro}/api/v0.1/verify")
            assert (
                st == 422
                and ver_bad["ok"] is False
                and ("invariants" in ver_bad or ver_bad.get("error", {}).get("code") == "INVARIANT_VIOLATION")
            ), (st, ver_bad)

            # 5) Start rrsw with --allow-import and import exported SpaceBundle into empty RRS-K store
            p_rrsw_imp = subprocess.Popen(
                [
                    args.rrsw, "--host", "127.0.0.1", "--port", str(port_rrsw_imp),
                    "--upstream", f"http://127.0.0.1:{port_rrsk_empty}",
                    "--allow-import",
                ],
                stdout=subprocess.PIPE, stderr=subprocess.PIPE,
            )
            procs.append(p_rrsw_imp)
            wait_ready(f"http://127.0.0.1:{port_rrsw_imp}/workbench/info", p_rrsw_imp, "rrsw-imp")

            base_imp = f"http://127.0.0.1:{port_rrsw_imp}"
            st, imp_info = http_json(f"{base_imp}/workbench/info")
            assert st == 200 and imp_info["mode"] == "read+import" and imp_info["allow_import"] is True, imp_info

            st, imp_res = http_json(
                f"{base_imp}/api/v0.1/bundles/import",
                method="POST",
                payload={"bundle": exported_bundle},
            )
            assert st in (200, 201) and imp_res["result"]["root_space_id"] == "sp_a", (st, imp_res)

            st, empty_spaces = http_json(f"{base_imp}/api/v0.1/spaces")
            assert st == 200 and any(s["space_id"] == "sp_a" for s in empty_spaces["result"]["spaces"]), empty_spaces

            # 6) External Elaboration Ingestion tests using rrsw-ingest-experimental-001.json
            fixture_path = os.path.join(
                os.path.dirname(os.path.abspath(__file__)),
                "fixtures",
                "rrsw-ingest-experimental-001.json",
            )
            with open(fixture_path, "r", encoding="utf-8") as f:
                exp_raw = f.read()
            exp_sha = hashlib.sha256(exp_raw.encode("utf-8")).hexdigest()

            # 6a) Without --allow-ingest, staging works but incorporate is blocked (405 INGEST_DISABLED)
            st, staged_ro = http_json(
                f"{base_ro}/workbench/ingest/proposals",
                method="POST",
                payload={"filename": "rrsw-ingest-experimental-001.json", "raw_json": exp_raw},
            )
            assert st == 201 and staged_ro["analysis"]["conforming"] is True, (st, staged_ro)
            ro_pid = staged_ro["proposal"]["proposal_id"]

            st, inc_blocked = http_json(
                f"{base_ro}/workbench/ingest/proposals/{ro_pid}/incorporate",
                method="POST",
                payload={"authorized_by": "Pesquisador Teste", "confirm": True},
            )
            assert st == 405 and inc_blocked["error"]["code"] == "INGEST_DISABLED", (st, inc_blocked)

            # 6b) Start rrsw with --allow-ingest + --ingest-dir + --rrsk-bin against clean empty RRS-K
            store_ingest = os.path.join(td, "store_ingest.json")
            run_rrsk(args.rrsk, ["init", "--store", store_ingest])
            port_rrsk_ing = free_port()
            port_rrsw_ing = free_port()
            ingest_dir = os.path.join(td, "ingest_data")

            p_rrsk_ing = subprocess.Popen(
                [args.rrsk, "serve", "--store", store_ingest, "--host", "127.0.0.1", "--port", str(port_rrsk_ing)],
                stdout=subprocess.PIPE, stderr=subprocess.PIPE,
            )
            procs.append(p_rrsk_ing)
            wait_ready(f"http://127.0.0.1:{port_rrsk_ing}/health", p_rrsk_ing, "rrsk-ingest")

            p_rrsw_ing = subprocess.Popen(
                [
                    args.rrsw, "--host", "127.0.0.1", "--port", str(port_rrsw_ing),
                    "--upstream", f"http://127.0.0.1:{port_rrsk_ing}",
                    "--allow-ingest", "--ingest-dir", ingest_dir, "--rrsk-bin", args.rrsk,
                ],
                stdout=subprocess.PIPE, stderr=subprocess.PIPE,
            )
            procs.append(p_rrsw_ing)
            wait_ready(f"http://127.0.0.1:{port_rrsw_ing}/workbench/info", p_rrsw_ing, "rrsw-ingest")
            base_ing = f"http://127.0.0.1:{port_rrsw_ing}"

            st, ing_info = http_json(f"{base_ing}/workbench/info")
            assert st == 200 and ing_info["allow_ingest"] is True and ing_info["ingest_ready"] is True, ing_info

            # Stage experimental proposal and verify exact byte preservation on disk
            st, staged_ing = http_json(
                f"{base_ing}/workbench/ingest/proposals",
                method="POST",
                payload={"filename": "rrsw-ingest-experimental-001.json", "raw_json": exp_raw},
            )
            assert st == 201 and staged_ing["proposal"]["original_sha256"] == exp_sha, (st, staged_ing)
            pid = staged_ing["proposal"]["proposal_id"]

            saved_orig_path = os.path.join(ingest_dir, pid, "original.json")
            with open(saved_orig_path, "r", encoding="utf-8") as f:
                assert f.read() == exp_raw, "original.json must preserve exact original bytes"

            # Space must NOT exist in live RRS-K before explicit authorization
            st, pre_spaces = http_json(f"{base_ing}/api/v0.1/spaces")
            assert st == 200 and len(pre_spaces["result"]["spaces"]) == 0, pre_spaces

            # Authorize and incorporate atomically
            st, inc_res = http_json(
                f"{base_ing}/workbench/ingest/proposals/{pid}/incorporate",
                method="POST",
                payload={
                    "authorized_by": "Pesquisador Teste",
                    "authorization_note": "Autorizado no teste de integracao",
                    "confirm": True,
                },
            )
            assert (
                st == 200
                and inc_res["ok"] is True
                and inc_res["root_space_id"] == "rrsw_experimento_ingestao_001"
                and inc_res["head_state_id"] == "rrsw_experimento_ingestao_001@r11"
                and inc_res["applied_transitions"] == 12
            ), (st, inc_res)

            # Verify constituted space and preserved elaboration provenance vs filled authorization
            st, space_state = http_json(f"{base_ing}/api/v0.1/spaces/rrsw_experimento_ingestao_001")
            assert st == 200
            r_state = space_state["result"]
            assert len(r_state["materialities"]) == 1
            assert len(r_state["identities"]) == 3
            assert len(r_state["descriptors"]) == 5
            assert len(r_state["relations"]) == 2

            st, prov_res = http_json(
                f"{base_ing}/api/v0.1/states/rrsw_experimento_ingestao_001@r11/provenance/id_aporte"
            )
            assert st == 200
            prov = prov_res["result"]["provenance"]
            assert prov["elaborated_by"] == "ChatGPT", prov
            assert prov["authorized_by"] == "Pesquisador Teste", prov
            assert prov["method"] == "leitura_estruturada_chatgpt", prov

            # Original file remains untouched after incorporation
            with open(saved_orig_path, "r", encoding="utf-8") as f:
                assert f.read() == exp_raw, "original.json must remain unaltered after incorporation"

            st, ver_ing = http_json(f"{base_ing}/api/v0.1/verify")
            assert st == 200 and ver_ing["ok"] is True, ver_ing

            # 6c) Atomic rollback demonstration: 12th op fails -> 0 partial spaces in live RRS-K
            bad_ops = json.loads(exp_raw)
            for op in bad_ops:
                op["params"]["space_id"] = "rrsw_experimento_falha_atomica"
            bad_ops[-1]["params"]["target_id"] = "id_inexistente"

            st, staged_fail = http_json(
                f"{base_ing}/workbench/ingest/proposals",
                method="POST",
                payload={"filename": "falha_atomica.json", "raw_json": json.dumps(bad_ops, ensure_ascii=False)},
            )
            assert st == 201 and staged_fail["analysis"]["conforming"] is False, staged_fail
            # Note: also test failure that passes static analyze_proposal but fails inside rrsk exec
            # (e.g. duplicate resource ID inside rrsk exec on 12th op)
            bad_exec_ops = json.loads(exp_raw)
            for op in bad_exec_ops:
                op["params"]["space_id"] = "rrsw_experimento_falha_atomica"
            bad_exec_ops[-1]["params"]["id"] = "rel_relato_aporte"  # duplicates op #10 relation id inside rrsk!

            st, staged_exec_fail = http_json(
                f"{base_ing}/workbench/ingest/proposals",
                method="POST",
                payload={"filename": "falha_exec_atomica.json", "raw_json": json.dumps(bad_exec_ops, ensure_ascii=False)},
            )
            assert st == 201 and staged_exec_fail["analysis"]["conforming"] is True, staged_exec_fail
            fail_pid = staged_exec_fail["proposal"]["proposal_id"]

            st, inc_fail = http_json(
                f"{base_ing}/workbench/ingest/proposals/{fail_pid}/incorporate",
                method="POST",
                payload={"authorized_by": "Pesquisador Teste", "confirm": True},
            )
            assert (
                st == 422
                and inc_fail["error"]["code"] == "EXECUTION_FAILED"
                and inc_fail["failed_op_index"] == 11
                and inc_fail["partial_live_mutation"] is False
            ), (st, inc_fail)

            # Confirm live RRS-K has NO partial space from the failed batch
            st, post_spaces = http_json(f"{base_ing}/api/v0.1/spaces")
            assert st == 200 and not any(
                s["space_id"] == "rrsw_experimento_falha_atomica" for s in post_spaces["result"]["spaces"]
            ), post_spaces
            st, missing_sp = http_json(f"{base_ing}/api/v0.1/spaces/rrsw_experimento_falha_atomica")
            assert st == 404, (st, missing_sp)
            st, ver_after_fail = http_json(f"{base_ing}/api/v0.1/verify")
            assert st == 200 and ver_after_fail["ok"] is True, ver_after_fail

        print("All rrsw_integration_rrsk tests passed.")
        return 0
    finally:
        if foreign_srv is not None:
            foreign_srv.shutdown()
            foreign_srv.server_close()
        for p in reversed(procs):
            stop_proc(p)


if __name__ == "__main__":
    sys.exit(main())
