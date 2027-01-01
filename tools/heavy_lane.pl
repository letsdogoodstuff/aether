#!/usr/bin/perl
# Part of tools/heavy.sh: waits for a lane, runs the command, and gives the lane back when it ends, however it ends.
# Usage: heavy_lane.pl <start of the lock files' names> <build|results|alone> <first: passes the queue, last: stands back, or empty> <command> [args...]
# The lanes are flock(2) locks on files that stay, which the system frees with the process:
#   the GPU's     held alone by "alone", shared by the pictures under way
#   two places    for "results": while one loads or compares, the other draws (the GPU was busy 47 % of the time with one, 2026-12-24)
#   the build's   held by "build" and by "alone"
# Usual jobs come through a door one after the other, and the first of them lets whoever passes the queue go ahead. A job that stands back
# goes through only when nobody is at the door.
use strict; use warnings; use Fcntl ':flock';

my ($locks, $kind, $passes, @command) = @ARGV; my ($first, $last) = ($passes eq 'first', $passes eq 'last'); my $since = time;
my %files;
sub file { my $name = shift; $files{$name} //= do { open(my $f, '>>', "$locks$name.lock") or die "$locks$name.lock: $!\n"; $f } }
sub take { my ($name, $how) = @_; flock(file($name), $how | LOCK_NB) }
sub leave { my $f = delete $files{$_[0]}; close $f if $f }
sub nap { select(undef, undef, undef, $_[0]) }

my $side = $kind eq 'build' ? '-build' : '';
my ($door, $ahead) = ("$side-door", "$side-ahead");
if ($last) { my $until = time + 1800; nap(1) until take($door, LOCK_EX) || time > $until }
flock(file($first ? $ahead : $door), $first ? LOCK_SH : LOCK_EX) or die "lock: $!\n";
# One that wants the GPU alone and passes the queue is let in by whoever else passes it: their pictures overlapped without a
# gap, and it waited for more than ten minutes (2026-12-25).
sub nobody { my $free = take($_[0], LOCK_EX); leave($_[0]); $free }
# Whoever has waited this long comes next, before those who pass the queue, or it never ends (38 minutes, 2026-12-25).
# A job that stands back does so for half an hour, and then it counts like the others (one had waited 53 minutes).
sub aged { time - $since > ($last ? 2700 : 900) }
sub my_turn { return 1 if $first || aged(); my $free = take($ahead, LOCK_EX); leave($ahead); $free }

if ($kind eq 'results') {
    my $place = '';
    my $kept = 0;
    until ($place) {
        if (!$kept && aged()) { flock(file('-next'), LOCK_SH) or die "lock: $!\n"; $kept = 1 }
        if (my_turn() && ($kept || nobody('-next'))) {
            if (take('-place1', LOCK_EX)) { $place = '-place1' }
            # The second only with memory to spare: 40 % free, as the system counts it.
            elsif (take('-place2', LOCK_EX)) { `/usr/sbin/sysctl -n kern.memorystatus_level` >= 40 ? $place = '-place2' : leave('-place2') }
        }
        nap(0.25) unless $place;
    }
    leave('-next');
    nap(0.25) until my_turn() && nobody('-alone-ahead') && take('', LOCK_SH);
} elsif ($kind eq 'build') {
    nap(0.25) until my_turn() && take('-build', LOCK_EX);
} else {
    nap(0.25) until my_turn();
    leave($door); leave($ahead);  # pictures may pass until the build is over
    # First the build's: the one under way may end, but no other begins before this, and the pictures go on meanwhile. The other way
    # round the GPU stood idle until the build had ended, up to five minutes (2026-12-26). Everybody takes these two in this order.
    flock(file('-build-ahead'), LOCK_SH) or die "lock: $!\n";
    nap(0.25) until take('-build', LOCK_EX);
    leave('-build-ahead');
    flock(file('-alone-ahead'), LOCK_SH) or die "lock: $!\n";
    nap(0.25) until take('', LOCK_EX);
    leave('-alone-ahead');
}
leave($door); leave($ahead);

my $child = fork() // die "fork: $!\n";
if (!$child) { exec { $command[0] } @command or die "$command[0]: $!\n" }  # the locks are closed for it
for my $name (qw(TERM INT HUP)) { $SIG{$name} = sub { kill $name, $child } }
1 while waitpid($child, 0) != $child;
exit($? & 127 ? 128 + ($? & 127) : $? >> 8);
