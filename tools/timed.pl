# usage: perl timed.pl SECONDS CMD...  Like timeout(1), which 10.9 lacks: ends
# CMD and everything it started. Status 142 if time ran out.
my $s = shift; my $p = fork; die unless defined $p;
if (!$p) { setpgrp(0, 0); exec @ARGV or exit 127 }
$SIG{ALRM} = sub { kill 'TERM', -$p; sleep 1; kill 'KILL', -$p; waitpid $p, 0; exit 142 };
$SIG{TERM} = $SIG{INT} = sub { kill 'TERM', -$p; exit 143 };
alarm $s; waitpid $p, 0; exit($? & 127 ? 128 + ($? & 127) : $? >> 8);
