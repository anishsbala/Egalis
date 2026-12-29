--------------------------- MODULE Egalis ---------------------------
EXTENDS Naturals, Sequences, FiniteSets
CONSTANTS N, Limit, Campaigners, MaxTerm, Seeded
S == 1..N
VARIABLES term, vote, role, grants, log, commit, applied, elected, cert, delayed
vars == <<term,vote,role,grants,log,commit,applied,elected,cert,delayed>>
All(x) == [i \in S |-> x]
Prefix(l,k) == SubSeq(l,1,k)
At(l,k) == IF k=0 THEN 0 ELSE l[k].t
Last(l) == At(l,Len(l))
Max(a,b) == IF a>b THEN a ELSE b
Min(a,b) == IF a<b THEN a ELSE b
Majority(v) == 2*Cardinality(v)>N
Init ==
  /\ term = All(IF Seeded THEN 1 ELSE 0)
  /\ vote = All(IF Seeded THEN 1 ELSE 0)
  /\ role = [i \in S |-> IF Seeded /\ i=1 THEN "L" ELSE "F"]
  /\ grants = All({})
  /\ log = All(<<>>)
  /\ commit = All(0)
  /\ applied = All(<<>>)
  /\ elected = IF Seeded THEN {[t|->1,id|->1,l|-><<>>]} ELSE {}
  /\ cert = {}
  /\ delayed = <<>>

Timeout(i) ==
  /\ i \in Campaigners /\ role[i] # "L" /\ term[i]<MaxTerm
  /\ term' = [term EXCEPT ![i]=@+1]
  /\ vote' = [vote EXCEPT ![i]=i]
  /\ role' = [role EXCEPT ![i]="C"]
  /\ grants' = [grants EXCEPT ![i]={i}]
  /\ UNCHANGED <<log,commit,applied,elected,cert,delayed>>

Fresh(a,b) == Last(a)>Last(b) \/ (Last(a)=Last(b) /\ Len(a)>=Len(b))
Vote(i,j) ==
  LET newer == term[i]>term[j]
      canVote == newer \/ vote[j] \in {0,i}
      yes == canVote /\ Fresh(log[i],log[j])
  IN /\ role[i]="C" /\ term[i]>=term[j]
     /\ term' = [term EXCEPT ![j]=term[i]]
     /\ vote' = [vote EXCEPT ![j]=IF yes THEN i ELSE IF newer THEN 0 ELSE @]
     /\ role' = [role EXCEPT ![j]=IF newer THEN "F" ELSE @]
     /\ grants' = [k \in S |-> IF k=i /\ yes THEN grants[k] \cup {j}
                               ELSE IF k=j /\ newer THEN {} ELSE grants[k]]
     /\ UNCHANGED <<log,commit,applied,elected,cert,delayed>>

Win(i) ==
  /\ role[i]="C" /\ Majority(grants[i])
  /\ role' = [role EXCEPT ![i]="L"]
  /\ grants' = [grants EXCEPT ![i]={}]
  /\ elected' = elected \cup {[t|->term[i],id|->i,l|->log[i]]}
  /\ UNCHANGED <<term,vote,log,commit,applied,cert,delayed>>

Propose(i) ==
  /\ role[i]="L" /\ Len(log[i])<Limit
  /\ log' = [log EXCEPT ![i]=Append(@,[t|->term[i],id|->i,k|->Len(log[i])+1])]
  /\ UNCHANGED <<term,vote,role,grants,commit,applied,elected,cert,delayed>>

RPC(i,j,p) == [dst|->j,t|->term[i],p|->p,prev|->At(log[i],p),
               l|->log[i],c|->commit[i]]
Save(m) ==
  /\ delayed= <<>> /\ delayed'= <<m>>
  /\ UNCHANGED <<term,vote,role,grants,log,commit,applied,elected,cert>>
Drop ==
  /\ delayed# <<>> /\ delayed'= <<>>
  /\ UNCHANGED <<term,vote,role,grants,log,commit,applied,elected,cert>>
Receive(m) ==
  LET j == m.dst
      ok == m.p<=Len(log[j]) /\ At(log[j],m.p)=m.prev
      n == Len(m.l)
      conflict == {k \in (m.p+1)..Min(n,Len(log[j])) : At(log[j],k)#At(m.l,k)}
      updated == IF conflict#{} \/ n>Len(log[j])
                 THEN Prefix(log[j],m.p) \o SubSeq(m.l,m.p+1,n) ELSE log[j]
  IN /\ term[j]<=m.t
     /\ term' = [term EXCEPT ![j]=m.t]
     /\ vote' = [vote EXCEPT ![j]=IF term[j]<m.t THEN 0 ELSE @]
     /\ role' = [role EXCEPT ![j]="F"]
     /\ grants' = [grants EXCEPT ![j]={}]
     /\ log' = [log EXCEPT ![j]=IF ok THEN updated ELSE @]
     /\ commit' = [commit EXCEPT ![j]=IF ok THEN Max(@,Min(m.c,n)) ELSE @]
     /\ UNCHANGED <<applied,elected,cert,delayed>>

Decide(i,k) ==
  LET pre == Prefix(log[i],k)
  IN /\ role[i]="L" /\ k>commit[i] /\ At(log[i],k)=term[i]
     /\ Majority({j \in S : Len(log[j])>=k /\ Prefix(log[j],k)=pre})
     /\ commit' = [commit EXCEPT ![i]=k]
     /\ cert' = cert \cup {[t|->term[i],l|->pre]}
     /\ UNCHANGED <<term,vote,role,grants,log,applied,elected,delayed>>
Apply(i) ==
  /\ Len(applied[i])<commit[i]
  /\ applied' = [applied EXCEPT ![i]=Append(@,log[i][Len(@)+1])]
  /\ UNCHANGED <<term,vote,role,grants,log,commit,elected,cert,delayed>>

Next ==
  \/ \E i \in S : Timeout(i) \/ Win(i) \/ Propose(i) \/ Apply(i)
                  \/ \E k \in 1..Len(log[i]) : Decide(i,k)
  \/ \E i,j \in S : i#j /\
       (Vote(i,j) \/ (role[i]="L" /\
         \E p \in 0..Len(log[i]) : Save(RPC(i,j,p)) \/ Receive(RPC(i,j,p))))
  \/ Drop
  \/ delayed# <<>> /\ Receive(delayed[1])

NoIndirect == ~(\E i \in S : Len(applied[i])=2 /\ At(applied[i],1)=1 /\
                 At(applied[i],2)=2 /\ {[t|->1,l|->Prefix(applied[i],1)]} \cap cert = {})
NoRepair == ~(\E i \in S : Len(log[i])>0 /\ At(log[i],1)=2 /\
               delayed# <<>> /\ delayed[1].dst=i /\ delayed[1].t=1 /\ Len(delayed[1].l)>0)
ElectionSafety == \A a,b \in elected : a.t=b.t => a.id=b.id
LogMatching == \A i,j \in S : \A k \in 1..Min(Len(log[i]),Len(log[j])) :
  At(log[i],k)=At(log[j],k) => Prefix(log[i],k)=Prefix(log[j],k)
LeaderCompleteness == \A a \in elected : \A b \in cert :
  a.t>b.t => Len(a.l)>=Len(b.l) /\ Prefix(a.l,Len(b.l))=b.l
ApplicationSafety == \A i \in S :
  /\ Len(applied[i])<=commit[i] /\ commit[i]<=Len(log[i])
  /\ applied[i]=Prefix(log[i],Len(applied[i]))
  /\ \A j \in S : LET k == Min(Len(applied[i]),Len(applied[j]))
                   IN Prefix(applied[i],k)=Prefix(applied[j],k)
Committed == \A i \in S : commit[i]>0 =>
  \E b \in cert : Len(b.l)>=commit[i] /\ Prefix(b.l,commit[i])=Prefix(log[i],commit[i])
Monotone == [][\A i \in S : commit'[i]>=commit[i] /\
             Prefix(log'[i],commit[i])=Prefix(log[i],commit[i])]_vars
=====================================================================
