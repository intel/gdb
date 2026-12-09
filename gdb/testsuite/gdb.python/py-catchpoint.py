# Copyright (C) 2026 Free Software Foundation, Inc.
# Copyright (C) 2026 Intel Corporation.

# This program is free software; you can redistribute it and/or modify
# it under the terms of the GNU General Public License as published by
# the Free Software Foundation; either version 3 of the License, or
# (at your option) any later version.
#
# This program is distributed in the hope that it will be useful,
# but WITHOUT ANY WARRANTY; without even the implied warranty of
# MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
# GNU General Public License for more details.
#
# You should have received a copy of the GNU General Public License
# along with this program.  If not, see <http://www.gnu.org/licenses/>.

# Test internal SIGSEGV signal catchpoint.  The stop handler makes
# an inferior call to the program itself to decide whether GDB should
# stop.  Used by py-catchpoint.exp.

import signal

import gdb


class QueryingSigsegv(gdb.Breakpoint):
    """Internal SIGSEGV catchpoint that passes a signal to the program only
    if the program confirms it with an inferior call.  Everything else
    stops as usual."""

    def stop(self):
        """Return False to pass an expected SIGSEGV to the program without
        stopping, True to stop.  An exception also results in a stop."""

        try:
            siginfo = gdb.parse_and_eval("$_siginfo")
            # The meaning of the other fields depends on the signal, so check
            # it first.  The catchpoint is set for SIGSEGV only.
            signo = int(siginfo["si_signo"])
        except gdb.error as ex:
            print(f"No signal information ({ex}): stopping.")
            return True

        if signo != signal.SIGSEGV:
            print(f"Signal {signo} is not SIGSEGV: stopping.")
            return True

        if not self.is_signal_expected():
            print("Unexpected SIGSEGV: stopping.")
            return True

        print("Expected SIGSEGV: not stopping.")
        return False

    def is_signal_expected(self):
        """Makes an inferior call with the program whether it expects this
        signal.  Return False on any failure, so that GDB stops."""
        # A signal raised by the query itself hits this catchpoint again.  GDB
        # detects the cycle, abandons the call and stops, so the query cannot
        # recurse.  For any other signal raised by the query, unwind-on-signal
        # makes GDB discard the call and restore the context of the original
        # signal before reporting the error.
        unwind_on_signal = gdb.parameter("unwind-on-signal")
        gdb.execute("set unwind-on-signal on", to_string=True)
        try:
            # The query sleeps, so the other threads report their own SIGSEGV
            # while this call runs.  GDB has to defer those events instead of
            # abandoning the call.
            return int(gdb.parse_and_eval("query_junk ()")) != 0
        except gdb.error as ex:
            print(f"the query failed: {ex}")
            return False
        finally:
            gdb.execute(
                f"set unwind-on-signal {'on' if unwind_on_signal else 'off'}",
                to_string=True,
            )
