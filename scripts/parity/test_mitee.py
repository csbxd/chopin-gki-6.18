#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Host-only scheduling and clock lifetime test, using synthetic RPCs."""
from pathlib import Path
from subprocess import run
from tempfile import TemporaryDirectory

base = Path(__file__).resolve().parent
src = (base.parents[1] / 'drivers/soc/tee/optee/smc_abi.c').read_text()
fixture = (base / 'mitee-clock.c.in').read_text()
helpers = src[src.index('static int mitee_spi_get('):src.index('/**\n * optee_handle_rpc()')]
dispatch = src[src.index('#define CHOPIN_MITEE_ENTRY_CPU'):src.index('/**\n * optee_smc_do_call_with_arg()')]
start = src.index('/* Initialize waiter */', src.index('static int optee_smc_do_call_with_arg('))
loop = src[start:src.index('optee_rpc_finalize_call(&call_ctx);', start)]
notify = src.split('arg->cmd == OPTEE_RPC_CMD_NOTIFICATION) {')[1].split('} else {')[0]
notify = notify.replace('handle_rpc_func_cmd(ctx, optee, arg, call_ctx);', 'can_enter();')
notify = notify.replace('optee->smc', 'instance.smc')
test = fixture.replace('/* DISPATCH */', helpers + dispatch).replace('/* CALL */', loop)
test = test.replace('/* NOTIFY */', notify)
with TemporaryDirectory() as tmp:
    binary = Path(tmp) / 'check'
    run(['cc', '-O2', '-std=gnu11', '-pthread', '-Wall', '-Werror', '-x', 'c',
         '-', '-o', binary], input=test, text=True, check=True)
    run([binary], timeout=20, check=True)
