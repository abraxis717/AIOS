"""The least a Python program needs that uses an installed libaios."""
import sys

import aios

with aios.Runtime(sys.argv[1] if len(sys.argv) > 1 else None) as runtime:
    with runtime.context(private_bytes=4096) as context, runtime.share(bytes(range(13)), copy=False) as numbers:
        number = context.submit(lambda task: numbers.view[12] ** 2).result(timeout=30)
    print("Python consumer: library %s, 12 squared on a lane is %d" % (runtime.version, number))
sys.exit(number != 144)
