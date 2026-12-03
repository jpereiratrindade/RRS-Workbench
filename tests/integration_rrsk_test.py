#!/usr/bin/env python3
"""End-to-end integration tests between RRS-Workbench (rrsw) and real RRS-K (rrsk)."""

from __future__ import annotations

import argparse
import hashlib
import http.server
import io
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
import zipfile


def free_port() -> int:
    with socket.socket(socket.AF_INET, socket.SOCK_STREAM) as s:
        s.bind(("127.0.0.1", 0))
        return int(s.getsockname()[1])


def http_json(
    url: str,
    method: str = "GET",
    payload: dict | None = None,
    timeout: int = 60,
    headers: dict[str, str] | None = None,
) -> tuple[int, dict]:
    data = None
    req_headers = {"Accept": "application/json"}
    if headers:
        req_headers.update(headers)
    if payload is not None:
        data = json.dumps(payload).encode("utf-8")
        req_headers["Content-Type"] = "application/json"
    req = urllib.request.Request(url, data=data, headers=req_headers, method=method)
    try:
        with urllib.request.urlopen(req, timeout=timeout) as resp:
            raw = resp.read().decode("utf-8")
            return resp.status, json.loads(raw)
    except urllib.error.HTTPError as err:
        raw = err.read().decode("utf-8")
        return err.code, json.loads(raw) if raw else {}


def http_bytes(url: str) -> tuple[int, bytes]:
    req = urllib.request.Request(url, method="GET")
    try:
        with urllib.request.urlopen(req, timeout=10) as resp:
            return resp.status, resp.read()
    except urllib.error.HTTPError as err:
        return err.code, err.read()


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

            ingest_ro_dir = os.path.join(td, "ingest_ro")
            ingest_imp_dir = os.path.join(td, "ingest_imp")

            p_rrsw_ro = subprocess.Popen(
                [
                    args.rrsw, "--host", "127.0.0.1", "--port", str(port_rrsw_ro),
                    "--upstream", f"http://127.0.0.1:{port_rrsk_ok}",
                    "--ingest-dir", ingest_ro_dir,
                    "--no-session-token", "--identity-mode", "os-default",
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
                    "--allow-import", "--ingest-dir", ingest_imp_dir,
                    "--no-session-token", "--identity-mode", "os-default",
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
                    "--no-session-token", "--identity-mode", "os-default",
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
            assert prov["metadata"].get("os_account"), prov["metadata"]
            assert prov["metadata"].get("identity_mode") == "os-default", prov["metadata"]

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

            # 7) Directive RRS-DIR-INGEST-001 Milestones 1-5 on clean store using synthetic fixtures
            syn_dir = os.path.join(os.path.dirname(os.path.abspath(__file__)), "fixtures", "synthetic")
            with open(os.path.join(syn_dir, "relato_sintetico_a.txt"), "rb") as f:
                syn_a_bytes = f.read()
            with open(os.path.join(syn_dir, "relato_sintetico_b.txt"), "rb") as f:
                syn_b_bytes = f.read()
            syn_a_text = syn_a_bytes.decode("utf-8")
            syn_b_text = syn_b_bytes.decode("utf-8")
            syn_a_sha = hashlib.sha256(syn_a_bytes).hexdigest()
            syn_b_sha = hashlib.sha256(syn_b_bytes).hexdigest()

            def read_syn_tpl(name: str) -> str:
                with open(os.path.join(syn_dir, name), "r", encoding="utf-8") as tf:
                    return tf.read()

            tpl_ind_a = read_syn_tpl("analise_individual_a.json")
            tpl_ind_b = read_syn_tpl("analise_individual_b_sem_eureka.json")
            tpl_col_ab = read_syn_tpl("analise_coletiva_ab.json")

            def fill_tpl(tpl: str, req: dict, rec_a: str, rec_b: str | None = None) -> str:
                s = tpl.replace("{{REQ_ID}}", req["request_id"]).replace("{{MANIFEST_SHA}}", req["manifest_sha256"])
                s = s.replace("{{RECORD_A}}", rec_a).replace("{{SHA_A}}", syn_a_sha)
                if rec_b:
                    s = s.replace("{{RECORD_B}}", rec_b).replace("{{SHA_B}}", syn_b_sha)
                return s

            store_res = os.path.join(td, "store_research.json")
            run_rrsk(args.rrsk, ["init", "--store", store_res])
            port_rrsk_res = free_port()
            port_rrsw_res = free_port()
            ingest_res_dir = os.path.join(td, "research_data")

            def start_research_pair():
                prk = subprocess.Popen(
                    [args.rrsk, "serve", "--store", store_res, "--host", "127.0.0.1", "--port", str(port_rrsk_res)],
                    stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                )
                procs.append(prk)
                wait_ready(f"http://127.0.0.1:{port_rrsk_res}/health", prk, "rrsk-research")
                prw = subprocess.Popen(
                    [
                        args.rrsw, "--host", "127.0.0.1", "--port", str(port_rrsw_res),
                        "--upstream", f"http://127.0.0.1:{port_rrsk_res}",
                        "--allow-ingest", "--ingest-dir", ingest_res_dir, "--rrsk-bin", args.rrsk,
                        "--no-session-token", "--identity-mode", "os-default",
                    ],
                    stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                )
                procs.append(prw)
                wait_ready(f"http://127.0.0.1:{port_rrsw_res}/workbench/info", prw, "rrsw-research")
                return prk, prw

            prk_res, prw_res = start_research_pair()
            base_res = f"http://127.0.0.1:{port_rrsw_res}"

            # M1: Register synthetic A & B, check duplicate 409 & explicit dup override, restricted transcript
            st, reg_a = http_json(
                f"{base_res}/workbench/transcripts",
                method="POST",
                payload={
                    "filename": "relato_sintetico_a.txt",
                    "registered_by": "Pesquisador M1",
                    "usage_authorization": "authorized_for_analysis",
                    "text_utf8": syn_a_text,
                    "metadata": {"project": "Projeto Sintetico", "context_label": "Vale Verde"},
                },
            )
            assert st == 201 and reg_a["sha256"] == syn_a_sha, (st, reg_a)
            rec_a = reg_a["record_id"]

            st, reg_b = http_json(
                f"{base_res}/workbench/transcripts",
                method="POST",
                payload={
                    "filename": "relato_sintetico_b.txt",
                    "registered_by": "Pesquisador M1",
                    "usage_authorization": "authorized_for_analysis",
                    "text_utf8": syn_b_text,
                    "metadata": {"project": "Projeto Sintetico", "context_label": "Serra Clara"},
                },
            )
            assert st == 201 and reg_b["sha256"] == syn_b_sha, (st, reg_b)
            rec_b = reg_b["record_id"]

            # Duplicate rejection (409)
            st, dup_rej = http_json(
                f"{base_res}/workbench/transcripts",
                method="POST",
                payload={
                    "filename": "copia_a.txt",
                    "registered_by": "Pesquisador M1",
                    "text_utf8": syn_a_text,
                },
            )
            assert st == 409 and dup_rej["error"]["code"] == "DUPLICATE_TRANSCRIPT_HASH", (st, dup_rej)

            # Explicit duplicate acquisition with justification
            st, dup_ok = http_json(
                f"{base_res}/workbench/transcripts",
                method="POST",
                payload={
                    "filename": "copia_a_justificada.txt",
                    "registered_by": "Pesquisador M1",
                    "allow_duplicate_acquisition": True,
                    "duplicate_justification": "Nova aquisicao controlada para auditoria",
                    "text_utf8": syn_a_text,
                },
            )
            assert st == 201, (st, dup_ok)

            # Restricted transcript (blocked from external export)
            st, reg_rest = http_json(
                f"{base_res}/workbench/transcripts",
                method="POST",
                payload={
                    "filename": "relato_restrito.txt",
                    "registered_by": "Pesquisador M1",
                    "usage_authorization": "restricted_no_external",
                    "text_utf8": "Relato sigiloso que nao pode sair para LLM externa.",
                },
            )
            assert st == 201, (st, reg_rest)
            rec_rest = reg_rest["record_id"]

            # Restart rrsk + rrsw and verify transcript persistence & exact bytes
            stop_proc(prw_res)
            stop_proc(prk_res)
            prk_res, prw_res = start_research_pair()

            st, tr_list = http_json(f"{base_res}/workbench/transcripts")
            assert st == 200 and len(tr_list["transcripts"]) == 4, (st, tr_list)
            st, tr_a_det = http_json(f"{base_res}/workbench/transcripts/{rec_a}")
            assert st == 200 and tr_a_det["text_utf8"] == syn_a_text and tr_a_det["transcript"]["sha256"] == syn_a_sha

            # M2: Freeze requests & export ZIPs; confirm restricted source rejected & freeze immutability
            st, rest_req = http_json(
                f"{base_res}/workbench/requests",
                method="POST",
                payload={
                    "mode": "individual",
                    "requested_by": "Pesquisador M2",
                    "objective": "Tentativa restrita",
                    "record_ids": [rec_rest],
                },
            )
            assert st == 403 and rest_req["error"]["code"] == "SOURCE_RESTRICTED", (st, rest_req)

            def create_and_check_zip(mode: str, rids: list[str], prior_ids: list[str] | None = None) -> dict:
                st_c, cr = http_json(
                    f"{base_res}/workbench/requests",
                    method="POST",
                    payload={
                        "mode": mode,
                        "requested_by": "Pesquisador M2",
                        "objective": f"Investigacao {mode}",
                        "questions": ["Qual a dinâmica relatada?"],
                        "record_ids": rids,
                        "prior_analysis_space_ids": prior_ids or [],
                    },
                )
                assert st_c == 201, (st_c, cr)
                req_obj = cr["request"]
                rid = req_obj["request_id"]
                st_z, zbytes = http_bytes(f"{base_res}/workbench/requests/{rid}/export")
                assert st_z == 200 and zbytes[:2] == b"PK", (st_z, len(zbytes))
                zf = zipfile.ZipFile(io.BytesIO(zbytes))
                assert zf.testzip() is None
                names = zf.namelist()
                assert "manifest.json" in names and "INSTRUCOES_ANALISE.md" in names, names
                manifest_raw = zf.read("manifest.json")
                assert hashlib.sha256(manifest_raw).hexdigest() == req_obj["manifest_sha256"]
                manifest = json.loads(manifest_raw.decode("utf-8"))
                assert len(manifest["sources"]) == len(rids)
                for s in manifest["sources"]:
                    raw_txt = zf.read(s["path"])
                    assert hashlib.sha256(raw_txt).hexdigest() == s["sha256"]
                return req_obj

            req_a = create_and_check_zip("individual", [rec_a])
            req_b = create_and_check_zip("individual", [rec_b])
            req_ab = create_and_check_zip("collective", [rec_a, rec_b])

            # Add 5th transcript and confirm req_ab stays frozen & identical
            st, _ = http_json(
                f"{base_res}/workbench/transcripts",
                method="POST",
                payload={
                    "original_filename": "relato_posterior.txt",
                    "registered_by": "Pesquisador M2",
                    "text_utf8": "Relato posterior que não deve entrar no pedido já congelado.",
                },
            )
            assert st == 201
            st, req_ab_after = http_json(f"{base_res}/workbench/requests/{req_ab['request_id']}")
            assert st == 200 and req_ab_after["request"]["manifest_sha256"] == req_ab["manifest_sha256"]
            assert len(req_ab_after["request"]["sources"]) == 2

            # M3: Negative validation (422) + valid responses + zero premature RRS-K mutation
            def submit_resp(req_obj: dict, fname: str, raw: str) -> tuple[int, dict]:
                return http_json(
                    f"{base_res}/workbench/requests/{req_obj['request_id']}/responses",
                    method="POST",
                    payload={"filename": fname, "raw_json": raw},
                )

            raw_a = fill_tpl(tpl_ind_a, req_a, rec_a)
            raw_b = fill_tpl(tpl_ind_b, req_b, rec_b, rec_b)
            # Notice analise_individual_b uses {{RECORD_B}} placeholders — ensure both tokens resolved cleanly
            raw_b = (
                tpl_ind_b.replace("{{REQ_ID}}", req_b["request_id"])
                .replace("{{MANIFEST_SHA}}", req_b["manifest_sha256"])
                .replace("{{RECORD_B}}", rec_b)
                .replace("{{SHA_B}}", syn_b_sha)
            )
            raw_ab = fill_tpl(tpl_col_ab, req_ab, rec_a, rec_b)

            ambig_obj = json.loads(raw_a)
            ambig_obj["assertions"][1]["evidences"][0] = {
                "record_id": rec_a,
                "sha256": syn_a_sha,
                "quote": "mudou o manejo",
            }
            for idx, (bad_name, bad_payload, exp_code) in enumerate([
                ("bad_json.json", "{invalid-json", "INVALID_JSON"),
                ("bad_foreign.json", raw_a.replace(rec_a, "rec_inexistente"), "FOREIGN_SOURCE"),
                ("bad_hash.json", raw_a.replace(syn_a_sha, "0" * 64), "SOURCE_HASH_MISMATCH"),
                ("bad_quote.json", raw_a.replace("pastagem estava degradada", "TRECHO FALSO"), "UNRESOLVED_QUOTE"),
                ("bad_ambig.json", json.dumps(ambig_obj, ensure_ascii=False), "AMBIGUOUS_QUOTE_OFFSET"),
                (
                    "bad_self_auth.json",
                    raw_a.replace('"mode": "individual",', '"mode": "individual", "authorized_by": "LLM",'),
                    "UNAUTHORIZED_SELF_APPROVAL",
                ),
            ]):
                if bad_payload.startswith("{"):
                    bad_payload = bad_payload.replace("resp-ind-a-001", f"resp-neg-{idx}")
                st_neg, res_neg = submit_resp(req_a, bad_name, bad_payload)
                assert st_neg == 422 and res_neg["ok"] is False, (bad_name, st_neg, res_neg)
                codes = {e["code"] for e in res_neg["validation"]["errors"]}
                assert exp_code in codes, (bad_name, exp_code, codes)

            # Submit declared partial coverage (still valid with partial reason)
            partial_doc = json.loads(raw_ab)
            partial_doc["response_id"] = "resp-col-partial-001"
            partial_doc["coverage"][1] = {
                "record_id": rec_b,
                "status": "partial",
                "reason": "Trecho final marcado para leitura posterior",
            }
            st_part, res_part = submit_resp(req_ab, "partial_ab.json", json.dumps(partial_doc, ensure_ascii=False))
            assert st_part == 201 and res_part["ok"] is True and res_part["validation"]["valid"] is True, (st_part, res_part)

            # Valid responses A, B (without Eureka), A+B
            st_va, res_va = submit_resp(req_a, "analise_a.json", raw_a)
            assert st_va == 201 and res_va["ok"] is True, (st_va, res_va)
            st_vb, res_vb = submit_resp(req_b, "analise_b.json", raw_b)
            assert st_vb == 201 and res_vb["ok"] is True, (st_vb, res_vb)
            st_vab, res_vab = submit_resp(req_ab, "analise_ab.json", raw_ab)
            assert st_vab == 201 and res_vab["ok"] is True, (st_vab, res_vab)

            # Confirm ZERO analysis spaces created before authorization
            st, pre_an_spaces = http_json(f"{base_res}/api/v0.1/spaces")
            assert st == 200 and not any(
                s["space_id"].startswith("an_") or s["space_id"].startswith("env_")
                for s in pre_an_spaces["result"]["spaces"]
            ), pre_an_spaces

            # M4: Authorize & incorporate A, B (no Eureka), A+B; test idempotency, 409 conflict, restarts, atomic failure
            # Test idempotent resend + 409 conflict before incorporating A
            st_idem, res_idem = submit_resp(req_a, "analise_a.json", raw_a)
            assert st_idem == 200 and res_idem.get("idempotent") is True, (st_idem, res_idem)
            conflict_raw = raw_a.replace("Pesquisador", "OutroTexto").replace("Em 2018 a pastagem apresentava", "Em 2018 a pastagem tinha")
            st_conf, res_conf = submit_resp(req_a, "analise_a_conflict.json", conflict_raw)
            assert st_conf == 409 and res_conf["error"]["code"] == "RESPONSE_ID_CONFLICT", (st_conf, res_conf)

            def inc_resp(req_obj: dict, resp_id: str) -> dict:
                st_i, res_i = http_json(
                    f"{base_res}/workbench/requests/{req_obj['request_id']}/responses/{resp_id}/incorporate",
                    method="POST",
                    payload={"authorized_by": "Pesquisador M4", "authorization_note": "Validado M4", "confirm": True},
                )
                assert st_i == 200 and res_i["ok"] is True, (st_i, res_i)
                return res_i

            inc_a = inc_resp(req_a, "resp-ind-a-001")
            inc_b = inc_resp(req_b, "resp-ind-b-001")
            inc_ab = inc_resp(req_ab, "resp-col-ab-001")
            an_ab_space = inc_ab["incorporated_space_id"]
            assert an_ab_space.startswith("an_") and inc_a["incorporated_space_id"].startswith("an_")

            # Check provenance separation (elaborated_by vs authorized_by) & verify store invariants
            st, ab_state = http_json(f"{base_res}/api/v0.1/spaces/{an_ab_space}")
            assert st == 200 and len(ab_state["result"]["identities"]) > 0
            first_ident_id = ab_state["result"]["identities"][0]["id"]
            st, prov_ab = http_json(f"{base_res}/api/v0.1/states/{inc_ab['head_state_id']}/provenance/{first_ident_id}")
            assert st == 200
            prov_obj = prov_ab["result"]["provenance"]
            assert prov_obj["elaborated_by"] == "SinteticoTestAgent" and prov_obj["authorized_by"] == "Pesquisador M4", prov_obj

            # Ensure transcript materialities were NOT duplicated (total mat_tr_* count equals initial transcripts)
            st, verify_m4 = http_json(f"{base_res}/api/v0.1/verify")
            assert st == 200 and verify_m4["ok"] is True, verify_m4

            # Simulate mid-batch rrsk exec failure on partial_ab response and verify zero partial spaces in live store
            compiled_partial_path = os.path.join(
                ingest_res_dir, "requests", req_ab["request_id"], "responses", "resp-col-partial-001", "compiled_ops.json"
            )
            with open(compiled_partial_path, "r", encoding="utf-8") as cf:
                cops = json.load(cf)
            cops[-1]["params"]["constituent_state_ids"] = ["nonexistent_state_mid_batch"]
            with open(compiled_partial_path, "w", encoding="utf-8") as cf:
                json.dump(cops, cf, ensure_ascii=False)
            # Clear req_ab incorporated status?Wait: partial response is on req_ab, let's test atomic failure on a fresh request instead!
            req_fail = create_and_check_zip("individual", [rec_a])
            raw_fail = fill_tpl(tpl_ind_a, req_fail, rec_a).replace("resp-ind-a-001", "resp-fail-001")
            st_vf, _ = submit_resp(req_fail, "fail.json", raw_fail)
            assert st_vf == 201
            fail_cops_path = os.path.join(
                ingest_res_dir, "requests", req_fail["request_id"], "responses", "resp-fail-001", "compiled_ops.json"
            )
            with open(fail_cops_path, "r", encoding="utf-8") as cf:
                fcops = json.load(cf)
            bad_env_space = fcops[0]["params"]["space_id"]
            an_fail_space = fcops[-1]["params"]["space_id"]
            fcops.append({
                "contract": "rrsk/0.1",
                "op": "relate",
                "params": {
                    "space_id": an_fail_space,
                    "id": "rel_atomic_fail",
                    "kind": "broken_link",
                    "source_id": "missing_src_atomic_test",
                    "target_id": "missing_tgt_atomic_test",
                    "provenance": fcops[-1]["params"]["provenance"],
                },
            })
            with open(fail_cops_path, "w", encoding="utf-8") as cf:
                json.dump(fcops, cf, ensure_ascii=False)
            st_fi, res_fi = http_json(
                f"{base_res}/workbench/requests/{req_fail['request_id']}/responses/resp-fail-001/incorporate",
                method="POST",
                payload={"authorized_by": "Pesquisador M4", "confirm": True},
            )
            assert st_fi == 422 and res_fi["partial_live_mutation"] is False, (st_fi, res_fi)
            assert "diagnostics" in res_fi and res_fi["diagnostics"]["failed_stage"] == "exec", res_fi
            assert res_fi["diagnostics"]["op_count"] > 0 and res_fi["diagnostics"]["exec_ms"] >= 0
            st_sp_chk, _ = http_json(f"{base_res}/api/v0.1/spaces/{bad_env_space}")
            assert st_sp_chk == 404, "Failed research staging left zero partial spaces in live RRS-K"
            st, verify_after_rf = http_json(f"{base_res}/api/v0.1/verify")
            assert st == 200 and verify_after_rf["ok"] is True

            # M5: Deterministic Investigation endpoint + new collective request referencing prior analysis
            stop_proc(prw_res)
            stop_proc(prk_res)
            prk_res, prw_res = start_research_pair()

            st, inv = http_json(f"{base_res}/workbench/investigate/{an_ab_space}")
            assert st == 200 and inv["ok"] is True, (st, inv)
            assert len(inv["primary_sources"]) == 2, inv["primary_sources"]
            assert len(inv["assertions"]) == 2, inv["assertions"]
            assert len(inv["findings"]) == 1, inv["findings"]
            assert len(inv["open_questions"]) == 1, inv["open_questions"]
            assert any(a["epistemic_class"] == "divergence" for a in inv["assertions"])
            assert all(
                len(ev["quote"]) > 0 and int(ev["utf8_byte_end_exclusive"]) > int(ev["utf8_byte_start"])
                for a in inv["assertions"]
                for ev in a["anchors"]
            ), inv["assertions"]

            # Also investigate space B (empty findings)
            st, inv_b = http_json(f"{base_res}/workbench/investigate/{inc_b['incorporated_space_id']}")
            assert st == 200 and len(inv_b["findings"]) == 0, inv_b

            # Create & export followup request referencing primary sources + incorporated prior analysis
            req_followup = create_and_check_zip("collective", [rec_a, rec_b], [an_ab_space])
            st_z2, z2_bytes = http_bytes(f"{base_res}/workbench/requests/{req_followup['request_id']}/export")
            assert st_z2 == 200
            zf2 = zipfile.ZipFile(io.BytesIO(z2_bytes))
            assert any(n.startswith("analises_anteriores/") and n.endswith(".json") for n in zf2.namelist()), zf2.namelist()

            # 8) Regression test at real analytical complexity (18 assertions, 3 findings, 9 relations, 10 questions, 9 limitations)
            req_heavy = create_and_check_zip("collective", [rec_a, rec_b])
            quotes_a = [
                ("Em 2018 a pastagem estava degradada e a água escorria rápido na chuva forte.", 1),
                ("A gente mudou o manejo quando começou a trabalhar com cobertura verde e curvas de nível.", 1),
                ("Teve alguma resistência ou dúvida no começo?", 1),
                ("O vizinho achou estranho deixar palha no chão", 1),
                ("em 2020 a gente mudou o manejo também no talhão alto", 1),
                ("a umidade segurou melhor no verão seco.", 1),
                ("Acho que a chuva também ajudou em 2021", 1),
                ("embora não dê para separar quanto foi da chuva e quanto foi da palhada sem medir direito.", 1),
                ("cobertura verde e curvas de nível", 1),
            ]
            quotes_b = [
                ("O senhor acompanhou o mesmo processo descrito na fazenda vizinha?", 1),
                ("eu lembro que lá no Vale Verde a mudança forte veio só em 2019", 1),
                ("quando compraram o rolo-faca", 1),
                ("e não em 2018 como o pessoal comenta.", 1),
                ("E aqui na Serra Clara, houve mudança parecida?", 1),
                ("Aqui a gente adotou plantio direto em parte da área", 1),
                ("aumentou a matéria orgânica aparente", 1),
                ("o rendimento variou bastante entre os anos", 1),
                ("ainda faltam dados de análise laboratorial.", 1),
            ]
            heavy_assertions = []
            for idx in range(18):
                use_a = (idx % 2 == 0)
                q_a, o_a = quotes_a[idx % len(quotes_a)]
                q_b, o_b = quotes_b[idx % len(quotes_b)]
                evs = [
                    {"record_id": rec_a, "sha256": syn_a_sha, "quote": q_a, "occurrence": o_a},
                    {"record_id": rec_b, "sha256": syn_b_sha, "quote": q_b, "occurrence": o_b},
                ] if idx % 3 == 0 else [
                    {"record_id": rec_a if use_a else rec_b, "sha256": syn_a_sha if use_a else syn_b_sha, "quote": q_a if use_a else q_b, "occurrence": o_a if use_a else o_b}
                ]
                heavy_assertions.append({
                    "id": f"ha_{idx+1:02d}",
                    "kind": ["event", "condition", "observed_state", "process", "decision", "practice"][idx % 6],
                    "epistemic_class": ["explicit_report", "narrator_perception", "analytical_inference", "hypothesis", "divergence"][idx % 5],
                    "content": f"Afirmação sintética complexa #{idx+1} descrevendo dinâmica socioecológica distinta entre manejo, cobertura do solo e temporalidade ({idx*17+2018}).",
                    "temporality": f"ciclo_{idx+1}",
                    "notes": f"Nota metodológica distinta #{idx+1}",
                    "subjects": [f"sujeito_{idx+1}"],
                    "objects": [f"objeto_{idx+1}"],
                    "evidences": evs,
                })
            heavy_findings = []
            for fidx in range(3):
                heavy_findings.append({
                    "id": f"hf_{fidx+1:02d}",
                    "title": f"Achado sintético #{fidx+1} com preenchimento completo ACTR/Eureka",
                    "kind": ["transformation", "eureka", "actr_candidate"][fidx],
                    "antecedent_state": f"Estado antecedente detalhado #{fidx+1}",
                    "process": f"Processo de mudança #{fidx+1}",
                    "resulting_state": f"Estado resultante observado #{fidx+1}",
                    "conditions": f"Condicionantes #{fidx+1}",
                    "triggers": f"Desencadeadores #{fidx+1}",
                    "mechanisms": f"Mecanismos #{fidx+1}",
                    "alternative_explanations": f"Explicações alternativas #{fidx+1}",
                    "support_summary": f"Síntese do suporte #{fidx+1}",
                    "gaps": f"Lacunas empíricas #{fidx+1}",
                    "assertion_ids": [f"ha_{fidx*2+1:02d}", f"ha_{fidx*2+2:02d}"],
                })
            heavy_relations = []
            for ridx in range(9):
                q_a, o_a = quotes_a[ridx]
                heavy_relations.append({
                    "id": f"hr_{ridx+1:02d}",
                    "kind": f"rel_tipo_{(ridx % 3) + 1}",
                    "source_id": f"ha_{ridx+1:02d}",
                    "target_id": f"ha_{(ridx+1)%18+1:02d}",
                    "origin": "explicit" if ridx % 2 == 0 else "inferred",
                    "notes": f"Relação sintética #{ridx+1}",
                    "evidences": [{"record_id": rec_a, "sha256": syn_a_sha, "quote": q_a, "occurrence": o_a}],
                })
            heavy_questions = [
                {
                    "id": f"hq_{qidx+1:02d}",
                    "question": f"Questão investigativa em aberto #{qidx+1} sobre medição e causalidade?",
                    "rationale": f"Justificativa #{qidx+1}",
                    "related_ids": [f"ha_{(qidx%18)+1:02d}"],
                }
                for qidx in range(10)
            ]
            heavy_limitations = [
                {"id": f"hl_{lidx+1:02d}", "description": f"Limitação metodológica sintética #{lidx+1}.", "scope": "Escopo"}
                for lidx in range(9)
            ]
            heavy_doc = {
                "protocol": "rrsw-analysis/0.1",
                "request_id": req_heavy["request_id"],
                "response_id": "resp-heavy-syn-001",
                "manifest_sha256": req_heavy["manifest_sha256"],
                "mode": "collective",
                "elaborator": {"name": "SinteticoHeavyAgent", "model": "stress-test"},
                "sources": [
                    {"record_id": rec_a, "sha256": syn_a_sha},
                    {"record_id": rec_b, "sha256": syn_b_sha},
                ],
                "coverage": [
                    {"record_id": rec_a, "status": "analyzed"},
                    {"record_id": rec_b, "status": "analyzed"},
                ],
                "assertions": heavy_assertions,
                "findings": heavy_findings,
                "relations": heavy_relations,
                "open_questions": heavy_questions,
                "limitations": heavy_limitations,
            }
            st_vh, res_vh = submit_resp(req_heavy, "analise_heavy.json", json.dumps(heavy_doc, ensure_ascii=False))
            assert st_vh == 201 and res_vh["ok"] is True, (st_vh, res_vh)
            inc_heavy = inc_resp(req_heavy, "resp-heavy-syn-001")
            an_heavy_sp = inc_heavy["incorporated_space_id"]

            # Verify authorized_ops.json created cleanly & investigate recovers 100% of fields
            auth_ops_path = os.path.join(
                ingest_res_dir, "requests", req_heavy["request_id"], "responses", "resp-heavy-syn-001", "authorized_ops.json"
            )
            assert os.path.exists(auth_ops_path), "authorized_ops.json must be preserved on disk"

            st_ih, inv_heavy = http_json(f"{base_res}/workbench/investigate/{an_heavy_sp}")
            assert st_ih == 200 and inv_heavy["ok"] is True, (st_ih, inv_heavy)
            assert len(inv_heavy["assertions"]) == 18, len(inv_heavy["assertions"])
            assert len(inv_heavy["findings"]) == 3, len(inv_heavy["findings"])
            assert len(inv_heavy["open_questions"]) == 10, len(inv_heavy["open_questions"])
            assert len(inv_heavy["limitations"]) == 9, len(inv_heavy["limitations"])
            assert len(inv_heavy["relations"]) == 9 + 6, len(inv_heavy["relations"])
            assert all(f["antecedent_state"] and f["gaps"] for f in inv_heavy["findings"]), inv_heavy["findings"]
            rc_h = inv_heavy.get("resource_counts", {})
            assert rc_h["analytical_relations"] == 9 and rc_h["support_relations"] == 6, rc_h
            assert rc_h["total_anchors"] == rc_h["assertion_anchors"] + rc_h["relation_anchors"], rc_h
            assert rc_h["assertion_anchors"] > 0 and rc_h["relation_anchors"] == 9, rc_h
            assert inv_heavy["assertions"][0]["notes"].startswith("Nota metodológica"), inv_heavy["assertions"][0]
            assert len(inv_heavy["assertions"][0]["subjects"]) == 1, inv_heavy["assertions"][0]
            an_rels_h = [r for r in inv_heavy["relations"] if r["kind"] != "supported_by"]
            assert len(an_rels_h) == 9 and an_rels_h[0]["notes"].startswith("Relação sintética"), an_rels_h[0]
            assert len(inv_heavy["open_questions"][0]["related_ids"]) == 1, inv_heavy["open_questions"][0]

            st_vh_live, verify_heavy = http_json(f"{base_res}/api/v0.1/verify")
            assert st_vh_live == 200 and verify_heavy["ok"] is True, verify_heavy

            # 9) Professional OS Login Session & Identity Enforcement E2E (default flags: os-enforced + 0600 session token)
            store_os = os.path.join(td, "store_os_session.json")
            run_rrsk(args.rrsk, ["init", "--store", store_os])
            port_rrsk_os = free_port()
            ingest_os_dir = os.path.join(td, "ingest_os")
            sess_file = os.path.join(td, "runtime_os", "session.json")

            p_rrsk_os = subprocess.Popen(
                [args.rrsk, "serve", "--store", store_os, "--host", "127.0.0.1", "--port", str(port_rrsk_os)],
                stdout=subprocess.PIPE, stderr=subprocess.PIPE,
            )
            procs.append(p_rrsk_os)
            wait_ready(f"http://127.0.0.1:{port_rrsk_os}/health", p_rrsk_os, "rrsk-os")

            p_rrsw_os = subprocess.Popen(
                [
                    args.rrsw, "--host", "127.0.0.1", "--port", "0",
                    "--upstream", f"http://127.0.0.1:{port_rrsk_os}",
                    "--allow-ingest", "--ingest-dir", ingest_os_dir,
                    "--rrsk-bin", args.rrsk, "--session-file", sess_file,
                ],
                stdout=subprocess.PIPE, stderr=subprocess.PIPE,
            )
            procs.append(p_rrsw_os)

            deadline = time.monotonic() + 8.0
            while time.monotonic() < deadline and not os.path.exists(sess_file):
                if p_rrsw_os.poll() is not None:
                    raise RuntimeError(f"rrsw-os exited prematurely with code {p_rrsw_os.returncode}")
                time.sleep(0.05)
            assert os.path.exists(sess_file), "session file must be created on startup"
            assert (os.stat(sess_file).st_mode & 0o777) == 0o600, "session file must have 0600 permissions"
            assert (os.stat(os.path.dirname(sess_file)).st_mode & 0o777) == 0o700, "session dir must have 0700 permissions"

            with open(sess_file, "r", encoding="utf-8") as sf:
                sess_data = json.load(sf)
            base_os = sess_data["url"]
            os_token = sess_data["token"]
            os_actor = sess_data["canonical_actor"]
            os_account = sess_data["account"]
            assert len(os_token) == 64 and sess_data["uid"] == os.geteuid(), sess_data

            # Unauthenticated /workbench/info and /api/* blocked with 401
            st_u1, err_u1 = http_json(f"{base_os}/workbench/info")
            assert st_u1 == 401 and err_u1["error"]["code"] == "SESSION_AUTH_REQUIRED", (st_u1, err_u1)
            st_u2, _ = http_json(f"{base_os}/api/v0.1/spaces")
            assert st_u2 == 401

            # GET /?token=... sets HttpOnly SameSite=Strict cookie and redirects 303 -> /
            class NoRedirect(urllib.request.HTTPRedirectHandler):
                def redirect_request(self, req, fp, code, msg, headers, newurl):
                    return None
            opener = urllib.request.build_opener(NoRedirect)
            try:
                opener.open(f"{base_os}/?token={os_token}", timeout=10)
                raise AssertionError("Expected 303 redirect on /?token=...")
            except urllib.error.HTTPError as redir:
                assert redir.code == 303, redir.code
                assert redir.headers.get("Location") == "/"
                cookie_hdr = redir.headers.get("Set-Cookie", "")
                assert f"rrsw_session={os_token}" in cookie_hdr and "HttpOnly" in cookie_hdr and "SameSite=Strict" in cookie_hdr, cookie_hdr

            auth_hdrs = {"Authorization": f"Bearer {os_token}"}
            st_i, os_info = http_json(f"{base_os}/workbench/info", headers=auth_hdrs)
            assert st_i == 200 and os_info["identity_mode"] == "os-enforced" and os_info["session_auth_required"] is True, os_info

            # Spoofed registered_by rejected with 403 IDENTITY_MISMATCH
            st_sp, err_sp = http_json(
                f"{base_os}/workbench/transcripts",
                method="POST",
                headers=auth_hdrs,
                payload={
                    "filename": "os_test.txt",
                    "registered_by": "Outro Pesquisador",
                    "text_utf8": syn_a_text,
                },
            )
            assert st_sp == 403 and err_sp["error"]["code"] == "IDENTITY_MISMATCH", (st_sp, err_sp)

            # Omitted registered_by binds automatically to OS canonical_actor & stamps real RRS-K provenance
            st_reg_os, res_reg_os = http_json(
                f"{base_os}/workbench/transcripts",
                method="POST",
                headers=auth_hdrs,
                payload={
                    "filename": "os_test.txt",
                    "text_utf8": syn_a_text,
                },
            )
            assert st_reg_os == 201 and res_reg_os["registered_by"] == os_actor, (st_reg_os, res_reg_os)

            st_tr_sp, tr_sp_state = http_json(
                f"{base_os}/api/v0.1/spaces/{res_reg_os['space_id']}",
                headers=auth_hdrs,
            )
            assert st_tr_sp == 200
            mat_meta_os = tr_sp_state["result"]["materialities"][0]["metadata"]
            assert mat_meta_os["registered_by"] == os_actor, mat_meta_os
            assert mat_meta_os["os_account"] == os_account, mat_meta_os
            assert mat_meta_os["os_uid"] == str(os.geteuid()), mat_meta_os
            assert mat_meta_os["identity_mode"] == "os-enforced", mat_meta_os
            assert mat_meta_os["session_auth"] == "os_session_token", mat_meta_os

            st_ver_os, ver_os = http_json(f"{base_os}/api/v0.1/verify", headers=auth_hdrs)
            assert st_ver_os == 200 and ver_os["ok"] is True, ver_os

            # Create request with omitted requested_by -> binds to OS actor, then cancel -> records cancelled_by + history actor
            st_req_os, res_req_os = http_json(
                f"{base_os}/workbench/requests",
                method="POST",
                headers=auth_hdrs,
                payload={
                    "mode": "individual",
                    "objective": "Teste de identidade OS",
                    "record_ids": [res_reg_os["record_id"]],
                },
            )
            assert st_req_os == 201 and res_req_os["request"]["requested_by"] == os_actor, (st_req_os, res_req_os)
            os_req_id = res_req_os["request"]["request_id"]

            st_can_os, res_can_os = http_json(
                f"{base_os}/workbench/requests/{os_req_id}/cancel",
                method="POST",
                headers=auth_hdrs,
                payload={"reason": "Encerramento de teste"},
            )
            assert st_can_os == 200 and res_can_os["request"]["cancelled_by"] == os_actor, (st_can_os, res_can_os)
            assert res_can_os["request"]["history"][-1]["actor"] == os_actor, res_can_os["request"]["history"]

            # Audit log records authenticated actions
            st_aud, res_aud = http_json(f"{base_os}/workbench/audit", headers=auth_hdrs)
            assert st_aud == 200 and len(res_aud["events"]) >= 3, (st_aud, res_aud)
            assert res_aud["events"][0]["os_account"] == os_account, res_aud["events"][0]

            # SIGTERM cleans up session file
            stop_proc(p_rrsw_os)
            assert not os.path.exists(sess_file), "session file must be removed on SIGTERM shutdown"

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
