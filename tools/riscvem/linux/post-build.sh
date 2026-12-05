#!/bin/sh
# エミュレータは遅いので、起動に要らないサービス（seedrng、syslogd、klogd、sysctl、
# modules、network、crond）を外す。login までの命令数がおよそ半分になる。
rm -f "$1"/etc/init.d/S??*
