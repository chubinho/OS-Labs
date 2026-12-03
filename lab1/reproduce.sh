#!/bin/sh
set -eu

lab_dir=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
repo_dir=${1:-"$lab_dir/.."}
repo_dir=$(CDPATH= cd -- "$repo_dir" && pwd)
evidence="$lab_dir/evidence"
scratch=$(mktemp -d)
trap 'rm -rf -- "$scratch"' EXIT
export LC_ALL=C

mkdir -p "$evidence"
{
    uname -smr
    ls --version | sed -n '1p'
    strace --version | sed -n '1p'
    cc --version | sed -n '1p'
    pkg-config --modversion libzmq
} > "$evidence/environment.log"

strace -s 160 -o "$evidence/ls.strace" ls -la / > "$evidence/ls.out"

for lab in lab2 lab3 lab4 lab5 lab6-8; do
    mkdir "$scratch/$lab"
    cp -R "$repo_dir/$lab/src" "$repo_dir/$lab/Makefile" "$scratch/$lab"
    make -s -C "$scratch/$lab"
done

(
    cd "$scratch/lab2"
    printf 'results.txt\n100 2 5\n-7 2\n' |
        timeout 20s strace -f -s 120 -o "$evidence/lab2.strace" \
            -e trace=%process,pipe,pipe2,dup2,dup3,read,write,openat,close \
            ./build/parent ./build/child > "$evidence/lab2.out" 2>&1
    cat results.txt >> "$evidence/lab2.out"
)

(
    cd "$scratch/lab3"
    timeout 20s strace -f -o "$evidence/lab3.strace" \
        -e trace=%process,mmap,mprotect,munmap,futex \
        ./build/mergesort -n 100000 -t 4 --verbose > "$evidence/lab3.out" 2>&1
)

(
    cd "$scratch/lab4"
    printf 'results.txt\n100 2 5\n-7 2\n' |
        timeout 20s strace -f -s 120 -o "$evidence/lab4.strace" \
            -e trace=%process,%signal,openat,unlink,unlinkat,ftruncate,fallocate,mmap,munmap,write,close \
            ./build/parent ./build/child > "$evidence/lab4.out" 2>&1
    cat results.txt >> "$evidence/lab4.out"
)

(
    cd "$scratch/lab5"
    printf '1 0 3.14159265 1\n2 48 18\n' |
        timeout 20s strace -o "$evidence/lab5-linked.strace" \
            -e trace=execve,openat,mmap,mprotect,munmap,write,close \
            ./build/linked > "$evidence/lab5-linked.out" 2>&1
    printf '1 0 3.14159265 1\n2 48 18\n0\n1 0 3.14159265 1\n2 48 18\n' |
        timeout 20s strace -o "$evidence/lab5-runtime.strace" \
            -e trace=execve,openat,mmap,mprotect,munmap,write,close \
            ./build/runtime > "$evidence/lab5-runtime.out" 2>&1
)

(
    cd "$scratch/lab6-8"
    printf '%s\n' 'create 10 -1' 'create 20 -1' 'exec 20 3 1 -2 6' 'exec 10 2 2147483647 2147483647' 'remove 20' exit |
        timeout 20s strace -f -s 120 -o "$evidence/lab6-8.strace" \
            -e trace=%process,%network,epoll_ctl,epoll_wait,poll,ppoll,unlink,unlinkat,rmdir \
            ./build/controller > "$evidence/lab6-8.out" 2>&1
)

(
    cd "$scratch/lab6-8"
    output="$evidence/lab6-8-heartbit.out"
    mkfifo console-input
    exec 3<> console-input
    timeout 20s strace -f -s 120 -o "$evidence/lab6-8-heartbit.strace" \
        -e trace=%process,%signal,%network,epoll_ctl,epoll_wait,poll,ppoll \
        ./build/controller < console-input > "$output" 2>&1 3>&- &
    tracer=$!

    await_output() {
        attempts=0
        until grep -Eq "$1" "$output"; do
            attempts=$((attempts + 1))
            if [ "$attempts" -ge 100 ] || ! kill -0 "$tracer" 2>/dev/null; then
                cat "$output" >&2
                return 1
            fi
            sleep 0.05
        done
    }

    printf '%s\n' 'create 10 -1' 'create 20 -1' >&3
    await_output '^Ok: [0-9]+$'
    attempts=0
    until worker_pid=$(awk '/^Ok: [0-9]+$/ && ++created == 2 { print $2; exit }' "$output") &&
        [ -n "$worker_pid" ]; do
        attempts=$((attempts + 1))
        [ "$attempts" -lt 100 ] && kill -0 "$tracer" 2>/dev/null || exit 1
        sleep 0.05
    done
    printf '%s\n' 'heartbit 100' 'exec 20 2 3 4' >&3
    await_output '^Ok:20: 7$'
    kill -KILL "$worker_pid"
    await_output '^Heartbit: node 20 is unavailable now$'
    printf '%s\n' 'exec 10 2 8 9' exit >&3
    exec 3>&-
    wait "$tracer"
    grep -Eq '^Ok:10: 17$' "$output"
)
