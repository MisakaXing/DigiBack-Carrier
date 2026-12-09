#!/usr/bin/python3
"""Thin forwarder: never execute a file from the removable medium."""
import os,sys
HOST='/opt/phaseone/update-v2/entry.py'
if __name__=='__main__':
 args=sys.argv[1:]
 os.execv('/usr/bin/python3',['python3','-I','-B',HOST,*args])
