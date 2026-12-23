#!/bin/sh
# Run every test (headless). Build first: ./autogen.sh && ./configure && make
# SLOW=0 skips the one-minute idle-timeout test.
cd "$(dirname "$0")/.." || exit 1
fail=0
for t in "fossil_test.py" "fossil_test.py blast" "fossil_test.py watchdog" \
         "share_test.py" "share_test.py count" \
         door_test.py server_test.py link_test.py console_test.py \
         multi_test.py acl_test.py admin_test.py; do
	echo "=== $t"
	# shellcheck disable=SC2086
	python3 test/$t > /tmp/d4d-test.out 2>&1
	rc=$?
	tail -2 /tmp/d4d-test.out
	[ $rc -eq 0 ] || { fail=1; cat /tmp/d4d-test.out; }
done
[ $fail -eq 0 ] && echo "ALL PASS" || echo "SOME TESTS FAILED"
exit $fail
