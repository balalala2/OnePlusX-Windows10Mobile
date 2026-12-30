#!/usr/bin/perl -w
# hv.pl <hive> <ops.txt>  (sua tai cho). Moi dong: OP \t duong_dan \t ten \t kieu \t hex
use strict; use Win::Hivex;
my($f,$o)=@ARGV; my $h=Win::Hivex->open($f,write=>1) or die; binmode(STDOUT,':utf8');
sub go{ my($p,$mk)=@_; my $n=$h->root(); for my $k(split /\\/,$p){ next if $k eq ''; my $c=$h->node_get_child($n,$k);
  if(!$c){ return undef unless $mk; $c=$h->node_add_child($n,$k); print "  + khoa $p\n"; } $n=$c;} return $n }
my %dv; my @dk;
sub flush_dv{ for my $p(@dk){ my $k=go($p,0); my %d=%{$dv{$p}}; my @s; for my $v($h->node_values($k)){ my $kk=$h->value_key($v); if($d{lc $kk}){delete $d{lc $kk};next} my($ty,$x)=$h->value_value($v); push @s,{key=>$kk,t=>$ty,value=>$x}; } print "  ! khong co gia tri $p :: $_\n" for keys %d; $h->node_set_values($k,\@s); } }
open(my $F,'<:utf8',$o) or die; my %c;
while(<$F>){ chomp; next if /^#/||!length; my($op,$p,$n,$t,$x)=split /\t/,$_,-1; $c{$op}++;
 if($op eq 'SET'){ my $k=go($p,1); $h->node_set_value($k,{key=>$n,t=>$t+0,value=>pack('H*',$x)}); }
 elsif($op eq 'KEY'){ go($p,1) }
 elsif($op eq 'DELK'){ my $k=go($p,0); if($k){$h->node_delete_child($k)}else{print "  ! khong co khoa $p\n"} }
 elsif($op eq 'DELV'){ if(!defined go($p,0)){print "  ! khong co $p\n";next} push @dk,$p unless $dv{$p}; $dv{$p}{lc $n}=1; }
 else{ die "op $op" } }
flush_dv(); $h->commit(undef); print join(' ',map{"$_=$c{$_}"} sort keys %c),"\n";
