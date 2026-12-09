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

# Signal catchpoints used by test_signal_catchpoints in py-breakpoint.exp.


class PassSigsegv(gdb.Breakpoint):
    """Catchpoint that never stops, the signal is passed to the program."""

    def stop(self):
        return False


class StopSigsegv(gdb.Breakpoint):
    """Catchpoint that always stops."""

    def stop(self):
        return True
