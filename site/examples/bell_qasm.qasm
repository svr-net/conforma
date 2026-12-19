OPENQASM 3.0;
include "stdgates.inc";
gate bell a, b {
  h a;
  cx a, b;
}
qubit[3] q;
bit[2] c;
bell q[0], q[1];
ctrl @ x q[0], q[2];
inv @ s q[2];
c[0] = measure q[0];
c[1] = measure q[1];
x q[2];
