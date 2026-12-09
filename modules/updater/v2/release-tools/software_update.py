#!/usr/bin/python3
"""Thin forwarder: never execute a file from the removable medium."""
import os,sys
HOST='/opt/phaseone/update-v2/entry.py'
if __name__=='__main__':
 args=sys.argv[1:]
 if args[:1]==['pack']:args[0]='pack-bin'
 os.execv('/usr/bin/python3',['python3','-I','-B',HOST,*args])
