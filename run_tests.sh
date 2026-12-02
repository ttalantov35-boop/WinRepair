#!/bin/sh
# Platform-independent core tests (Linux/WSL/MSYS2): ./run_tests.sh
set -e   # stop on the first failing test so CI reports it
g++ -std=c++17 -Wall -Wextra tests/test_core.cpp -o /tmp/wr_core_test && /tmp/wr_core_test
g++ -std=c++17 -Wall -Wextra tests/test_playbooks.cpp -o /tmp/wr_pb_test && /tmp/wr_pb_test
g++ -std=c++17 -Wall -Wextra tests/test_lang.cpp -o /tmp/wr_lang_test && /tmp/wr_lang_test
g++ -std=c++17 -Wall -Wextra tests/test_rescue.cpp -o /tmp/wr_rescue_test && /tmp/wr_rescue_test
g++ -std=c++17 -Wall -Wextra tests/test_ntfs.cpp -o /tmp/wr_ntfs_test && /tmp/wr_ntfs_test
g++ -std=c++17 -Wall -Wextra tests/test_carve.cpp -o /tmp/wr_carve_test && /tmp/wr_carve_test
g++ -std=c++17 -Wall -Wextra tests/test_fatdir.cpp -o /tmp/wr_fatdir_test && /tmp/wr_fatdir_test
g++ -std=c++17 -Wall -Wextra tests/test_image.cpp -o /tmp/wr_image_test && /tmp/wr_image_test
g++ -std=c++17 -Wall -Wextra tests/test_verify.cpp -o /tmp/wr_verify_test && /tmp/wr_verify_test
g++ -std=c++17 -Wall -Wextra tests/test_health.cpp -o /tmp/wr_health_test && /tmp/wr_health_test
g++ -std=c++17 -Wall -Wextra tests/test_ptbackup.cpp -o /tmp/wr_ptbackup_test && /tmp/wr_ptbackup_test
g++ -std=c++17 -Wall -Wextra tests/test_services.cpp -o /tmp/wr_services_test && /tmp/wr_services_test
g++ -std=c++17 -Wall -Wextra tests/test_kdump.cpp -o /tmp/wr_kdump_test && /tmp/wr_kdump_test
g++ -std=c++17 -Wall -Wextra tests/test_sysrepair.cpp -o /tmp/wr_sysrepair_test && /tmp/wr_sysrepair_test
python3 tools/i18n_check.py
python3 - <<'PY'
import glob,sys
rc=open('res/app.rc',encoding='utf-8').read()
miss=[f for f in sorted(glob.glob('Playbooks/*.wrp')) if f.split('/')[-1] not in rc]
print('playbooks not embedded in app.rc:', miss)
sys.exit(1 if miss else 0)
PY
