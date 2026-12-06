#
# Ath - The Distributed Filesystem
#
# Copyright (C) 2026 Tom Cully <mail@tomcully.com>
# Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
#

# athd is the daemon: a store node of an Ath cluster, a mount, or both.
add_executable(athd athd.cpp)
target_link_libraries(athd PRIVATE ath ath_warnings)
