#!/usr/bin/env python3
"""Keep XNU's __pthread_testcancel(1) list and the emulation's CANCELATION_POINT() in step.

Usage: check-cancel-points.py [root] | --selftest
Reads both sides under root/src/external/xnu, prints every divergence, and exits 1
when a point is missing, extra, or justified by an exception that is no longer needed.
"""
import os
import re
import shutil
import subprocess
import sys
import tempfile

XNU = os.path.join('src', 'external', 'xnu', 'bsd')
EMU = os.path.join('src', 'external', 'xnu', 'darling', 'src', 'libsystem_kernel',
                   'emulation', 'src', 'xnu_syscall', 'bsd', 'impl')

# START_EXCEPTIONS
# Entries are keyed by the side that has the unmatched name; each carries its reason.
# An entry whose name is no longer unmatched is an error: exceptions must not rot.
EXCEPTIONS = {
	'xnu': {
		'ulock_wait2': 'XNU tests cancel only with ULF_WAIT_CANCEL_POINT; our ulock_wait opens the region under the same flag',
		'aio_suspend': 'no emulation call',
		'connectx': 'no emulation call',
		'disconnectx': 'no emulation call',
		'msgrcv': 'no emulation call',
		'msgsnd': 'no emulation call',
		'peeloff': 'no emulation call',
		'preadv': 'no emulation call',
		'pwritev': 'no emulation call',
	},
	'ours': {
		'psynch_cvwait': 'XNU tests in libpthread around the call; the server ends this wait and drops the mutex',
		'semwait_signal': 'XNU has no __pthread_testcancel(1) here; the emulation keeps the point for a sleeping cond wait',
	},
}
# END_EXCEPTIONS

# Name differences where the two sides implement the same call under another name.
ALIASES = {('ours', 'ulock_wait'): 'ulock_wait2'}

KEYWORDS = ('if', 'for', 'while', 'switch', 'return', 'sizeof')


def strip(name):
	for prefix in ('sys_', '__'):
		if name.startswith(prefix):
			return name[len(prefix):]
	return name


def function_at(lines, index):
	"""The enclosing C function definition name, searching backwards from a body line."""
	for j in range(index, -1, -1):
		s = lines[j]
		if not s.strip() or s.startswith((' ', '\t', '}', '#', '/', '*')):
			continue
		m = re.match(r'^([A-Za-z_][A-Za-z0-9_* \t]*?)\s+([A-Za-z_][A-Za-z0-9_]*)\s*\(', s)
		if m and m.group(2) not in KEYWORDS:
			if ';' in ''.join(lines[j:j + 4]).split('{')[0]:
				continue
			return m.group(2)
		m = re.match(r'^([A-Za-z_][A-Za-z0-9_]*)\s*\(', s)
		if m:
			return m.group(1)
	return '?'


def points(root, directory, marker):
	base = os.path.join(root, directory)
	found = {}
	if not os.path.isdir(base):
		return found
	for parent, _, files in os.walk(base):
		for name in sorted(files):
			if not name.endswith('.c'):
				continue
			path = os.path.join(parent, name)
			lines = open(path, errors='replace').read().split('\n')
			for i, line in enumerate(lines):
				if marker in line:
					fn = strip(function_at(lines, i))
					found.setdefault(fn, []).append(os.path.relpath(path, root) + ':' + str(i + 1))
	return found


def check(root):
	xnu = points(root, XNU, '__pthread_testcancel(1)')
	ours = points(root, EMU, 'CANCELATION_POINT()')
	# The two conditional points open the same region under a flag instead of using the macro.
	ours.update(points(root, EMU, 'darling_cancel_region_enter('))
	matched = set(ours)
	for name in ours:
		other = ALIASES.get(('ours', name))
		if other and other in xnu:
			matched.add(other)
	missing = sorted(set(xnu) - matched)
	extra = sorted(set(ours) - set(xnu) - {n for (s, n), other in ALIASES.items() if s == 'ours' and other in xnu})
	bad = []
	for name in missing:
		if name not in EXCEPTIONS['xnu']:
			bad.append('missing point: ' + name + ' (' + ', '.join(xnu[name][:3]) + ')')
	for name in extra:
		if name not in EXCEPTIONS['ours']:
			bad.append('extra point: ' + name + ' (' + ', '.join(ours[name][:3]) + ')')
	for side, unmatched in (('xnu', set(missing)), ('ours', set(extra))):
		aliased = {n for (s, n) in ALIASES if s == side} | {v for (s, _), v in ALIASES.items() if s != side}
		for name in sorted(EXCEPTIONS[side]):
			if name not in unmatched and name not in aliased:
				bad.append('unused exception on ' + side + ': ' + name)
	for line in bad:
		print('CANCEL-POINTS BAD ' + line)
	print('CANCEL-POINTS %s xnu=%d ours=%d exceptions=%d bad=%d' %
	      ('FAIL' if bad else 'pass', len(xnu), len(ours),
	       len(EXCEPTIONS['xnu']) + len(EXCEPTIONS['ours']), len(bad)))
	return 1 if bad else 0


def write(path, text):
	os.makedirs(os.path.dirname(path), exist_ok=True)
	open(path, 'w').write(text)


def fixture(root, exceptions):
	src = open(__file__, errors='replace').read()
	src, n = re.subn(r'(?ms)^EXCEPTIONS = \{$.*?^\}$', lambda _: 'EXCEPTIONS = ' + repr(exceptions), src)
	assert n == 1
	write(os.path.join(root, 'build-freebsd', 'check-cancel-points.py'), src)
	x = os.path.join(root, XNU)
	e = os.path.join(root, EMU, 'unistd')
	write(os.path.join(x, 'sys_generic.c'),
	      'read(struct proc *p)\n{\n\t__pthread_testcancel(1);\n}\n')
	write(os.path.join(e, 'read.c'),
	      'long sys_read(int fd)\n{\n\tCANCELATION_POINT();\n\treturn sys_read_nocancel(fd);\n}\n')


def run(root):
	r = subprocess.run([sys.executable, os.path.join(root, 'build-freebsd', 'check-cancel-points.py'), root],
	                   capture_output=True, text=True)
	return r.returncode, r.stdout.strip()


def selftest():
	tmp = tempfile.mkdtemp(prefix='cancel-points-selftest.')
	try:
		cases = []
		root = os.path.join(tmp, 'base')
		fixture(root, {'xnu': {}, 'ours': {}})
		rc, out = run(root)
		cases.append(('baseline', rc == 0 and 'CANCEL-POINTS pass' in out, out))

		root = os.path.join(tmp, 'extra-point')
		fixture(root, {'xnu': {}, 'ours': {}})
		write(os.path.join(root, EMU, 'unistd', 'bogus.c'),
		      'long sys_bogus(int fd)\n{\n\tCANCELATION_POINT();\n\treturn 0;\n}\n')
		rc, out = run(root)
		cases.append(('extra point', rc == 1 and 'extra point: bogus' in out, out))

		root = os.path.join(tmp, 'missing-point')
		fixture(root, {'xnu': {}, 'ours': {}})
		write(os.path.join(root, EMU, 'unistd', 'read.c'),
		      'long sys_read(int fd)\n{\n\treturn sys_read_nocancel(fd);\n}\n')
		rc, out = run(root)
		cases.append(('missing point', rc == 1 and 'missing point: read' in out, out))

		root = os.path.join(tmp, 'extra-exception')
		fixture(root, {'xnu': {'ghost': 'no longer needed'}, 'ours': {}})
		rc, out = run(root)
		cases.append(('extra exception', rc == 1 and 'unused exception on xnu: ghost' in out, out))

		for name, ok, out in cases:
			print('SELFTEST %s %s: %s' % ('pass' if ok else 'FAIL', name, out.replace('\n', ' | ')))
		return 0 if all(ok for _, ok, _ in cases) else 1
	finally:
		shutil.rmtree(tmp, ignore_errors=True)


if __name__ == '__main__':
	if len(sys.argv) > 1 and sys.argv[1] == '--selftest':
		sys.exit(selftest())
	sys.exit(check(sys.argv[1] if len(sys.argv) > 1 else os.getcwd()))
