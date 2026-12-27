--$
--
-- SPDX-License-Identifier: LGPL-2.1-or-later
--
-- xRCU: a Read-Copy-Update (RCU) implementation based on
-- Quiescent Hazard-Based Reclamation (QHBR).
--
-- Copyright (C) 2027 Subhadip Roy Chowdhury <mail@argmax.in>
--
-- This library is free software; you can redistribute it and/or modify it
-- under the terms of the GNU Lesser General Public License as published by the
-- Free Software Foundation; either version 2.1 of the License, or (at your
-- option) any later version.
--
-- This library is distributed in the hope that it will be useful, but WITHOUT
-- ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or
-- FITNESS FOR A PARTICULAR PURPOSE. See the GNU Lesser General Public License
-- for more details.
--
-- You should have received a copy of the GNU Lesser General Public License
-- along with this library; if not, write to the Free Software Foundation, Inc.,
-- 51 Franklin Street, Fifth Floor, Boston, MA 02110-1301 USA

/-!
Formal verification of xRCU (`xrcu.c`) in Lean 4:
- `Xrcu.Quorum` : Grace-period safety, multi-monitor quorum, and wakeup protocol
- `Xrcu.Hazard` : Hazard-pointer scanner safety (ordered moves and checked scanner)
- `Xrcu.Weak`   : Reader/monitor and hazard-pointer ordering under weak memory
- `Xrcu.Filter` : Bloom filter (`hzhash`) and binary search (`hzhas`) soundness
- `Xrcu.Slab`   : Slab partition and callback conservation (`slabrun`)
-/

namespace Xrcu

theorem ifT {α : Type} {c : Prop} [d : Decidable c] {a b : α} (h : c) :
    (if c then a else b) = a := by
  cases d with
  | isTrue _ => rfl
  | isFalse hn => exact absurd h hn

theorem ifF {α : Type} {c : Prop} [d : Decidable c] {a b : α} (h : ¬c) :
    (if c then a else b) = b := by
  cases d with
  | isTrue hp => exact absurd hp h
  | isFalse _ => rfl

def upd {ι α : Type} [DecidableEq ι] (f : ι → α) (m : ι) (v : α) : ι → α :=
  fun k => if k = m then v else f k

theorem upd_eq {ι α : Type} [DecidableEq ι] (f : ι → α) (m : ι) (v : α) :
    upd f m v m = v := ifT rfl

theorem upd_ne {ι α : Type} [DecidableEq ι] (f : ι → α) {m k : ι} (v : α)
    (h : k ≠ m) : upd f m v k = f k := ifF h

/-! ## 1. Quorum, Grace-Period Safety, and Wakeup Protocol -/

namespace Quorum

/-- Monitor sleep phase relative to `monsleep`:
    `armed` holds `l->lock` with `EVSLEEP` set; `blocked` is inside `cnd_wait`/`cnd_timedwait`. -/
inductive Phase where
  | run | armed | blocked

/-- System state with `n` monitors (leaves) and `r` reader slots. -/
structure State (n r : Nat) where
  tgp     : Nat
  cgp     : Nat
  rem     : Nat
  pub     : Option (Fin n)
  agp     : Fin n → Nat
  rep     : Fin n → Bool
  ph      : Fin n → Phase
  timed   : Fin n → Bool
  evWork  : Fin n → Bool
  evSleep : Fin n → Bool
  signal  : Fin n → Bool
  toWake  : Fin n → Fin n → Bool
  on      : Fin r → Bool
  qs      : Fin r → Nat
  snap    : Fin r → Nat
  watch   : Fin r → Bool
  retired : Bool
  stamp   : Option Nat
  holds   : Fin r → Bool

variable {n r : Nat}

/-- Enqueues a `wakeothers(m)` broadcast to all monitors other than `m`. -/
def enqueue (t : Fin n → Fin n → Bool) (m : Fin n) : Fin n → Fin n → Bool :=
  fun a b => if a = m then (if b = m then t a b else true) else t a b

def init (n r : Nat) : State n r where
  tgp     := 0
  cgp     := 0
  rem     := n
  pub     := none
  agp     := fun _ => 0
  rep     := fun _ => true
  ph      := fun _ => .run
  timed   := fun _ => false
  evWork  := fun _ => false
  evSleep := fun _ => false
  signal  := fun _ => false
  toWake  := fun _ _ => false
  on      := fun _ => false
  qs      := fun _ => 0
  snap    := fun _ => 0
  watch   := fun _ => false
  retired := false
  stamp   := none
  holds   := fun _ => false

/-- Transition relation parameterized by `home`, mapping each reader slot to its leaf monitor. -/
inductive Step (home : Fin r → Fin n) : State n r → State n r → Prop where
  | extWake (s : State n r) (k : Fin n) :
      Step home s { s with
        evWork := upd s.evWork k true
        signal := upd s.signal k (s.signal k || s.evSleep k) }
  | wake (s : State n r) (m k : Fin n) (h : s.toWake m k = true) :
      Step home s { s with
        toWake := upd s.toWake m (upd (s.toWake m) k false)
        evWork := upd s.evWork k true
        signal := upd s.signal k (s.signal k || s.evSleep k) }
  | gpStart (s : State n r) (m : Fin n)
      (hRun : s.ph m = .run) (hIdle : s.tgp = s.cgp) :
      Step home s { s with tgp := s.tgp + 1, toWake := enqueue s.toWake m }
  | gpSnap (s : State n r) (m : Fin n)
      (hRun : s.ph m = .run) (hNeed : s.agp m < s.tgp) :
      Step home s { s with
        agp   := upd s.agp m s.tgp
        rep   := upd s.rep m false
        snap  := fun i => if home i = m then s.qs i else s.snap i
        watch := fun i => if home i = m then s.on i else s.watch i }
  | gpPoll (s : State n r) (i : Fin r)
      (hRun : s.ph (home i) = .run)
      (hPass : s.qs i ≠ s.snap i ∨ s.on i = false) :
      Step home s { s with watch := upd s.watch i false }
  | reportDec (s : State n r) (m : Fin n)
      (hRun : s.ph m = .run) (hAgp : s.agp m = s.tgp) (hOwe : s.rep m = false)
      (hQuiet : ∀ i, home i = m → s.watch i = false) (hRem : 1 < s.rem) :
      Step home s { s with rem := s.rem - 1, rep := upd s.rep m true }
  | reportLast (s : State n r) (m : Fin n)
      (hRun : s.ph m = .run) (hAgp : s.agp m = s.tgp) (hOwe : s.rep m = false)
      (hQuiet : ∀ i, home i = m → s.watch i = false) (hRem : s.rem = 1) :
      Step home s { s with rem := n, rep := upd s.rep m true, pub := some m }
  | publish (s : State n r) (m : Fin n) (h : s.pub = some m) :
      Step home s { s with
        cgp := s.agp m, pub := none, toWake := enqueue s.toWake m }
  | consume (s : State n r) (m : Fin n) (hRun : s.ph m = .run) :
      Step home s { s with evWork := upd s.evWork m false }
  | arm (s : State n r) (m : Fin n) (t : Bool)
      (hRun : s.ph m = .run) (hNoEv : s.evWork m = false)
      (hIdle : t = false → s.rep m = true) :
      Step home s { s with
        ph      := upd s.ph m .armed
        timed   := upd s.timed m t
        evSleep := upd s.evSleep m true }
  | block (s : State n r) (m : Fin n)
      (h : s.ph m = .armed) (hSync : s.agp m = s.tgp) :
      Step home s { s with ph := upd s.ph m .blocked }
  | abort (s : State n r) (m : Fin n) (h : s.ph m = .armed) :
      Step home s { s with
        ph := upd s.ph m .run, evSleep := upd s.evSleep m false }
  | resume (s : State n r) (m : Fin n) (h : s.ph m = .blocked) :
      Step home s { s with
        ph := upd s.ph m .run, evSleep := upd s.evSleep m false }
  | deliver (s : State n r) (m : Fin n)
      (h : s.signal m = true) (hLock : s.ph m ≠ .armed) :
      Step home s { s with
        ph      := upd s.ph m .run
        evSleep := upd s.evSleep m false
        signal  := upd s.signal m false }
  | quiesce (s : State n r) (i : Fin r) :
      Step home s { s with
        qs := upd s.qs i (s.qs i + 1), holds := upd s.holds i false }
  | offline (s : State n r) (i : Fin r) :
      Step home s { s with
        qs    := upd s.qs i (s.qs i + 1)
        on    := upd s.on i false
        holds := upd s.holds i false }
  | online (s : State n r) (i : Fin r) :
      Step home s { s with on := upd s.on i true }
  | register (s : State n r) (i : Fin r) (h : s.on i = false) :
      Step home s { s with
        qs := upd s.qs i (s.qs i + 1)
        on := upd s.on i true }
  | retire (s : State n r) (h : s.retired = false) :
      Step home s { s with retired := true, holds := s.on }
  | doStamp (s : State n r) (h : s.retired = true) (hNew : s.stamp = none) :
      Step home s { s with stamp := some (s.tgp + 1) }

inductive Reachable (home : Fin r → Fin n) : State n r → Prop where
  | init : Reachable home (init n r)
  | step {s s' : State n r} : Reachable home s → Step home s s' → Reachable home s'

/-- Index `0` in `Fin (n + 1)` without introducing `propext`. -/
def first (n : Nat) : Fin (n + 1) := ⟨0, Nat.succ_pos n⟩

def count : {n : Nat} → (Fin n → Bool) → Nat
  | 0,     _ => 0
  | _ + 1, p => count (fun i => p i.succ) + (p (first _)).toNat

theorem count_congr : ∀ {n : Nat} {p q : Fin n → Bool},
    (∀ k, p k = q k) → count p = count q
  | 0,     _, _, _ => rfl
  | n + 1, p, q, h => by
    show count (fun i => p i.succ) + (p (first n)).toNat
       = count (fun i => q i.succ) + (q (first n)).toNat
    rw [count_congr (fun i => h i.succ), h (first n)]

theorem count_all : ∀ {n : Nat} {p : Fin n → Bool},
    (∀ k, p k = true) → count p = n
  | 0,     _, _ => rfl
  | n + 1, p, h => by
    show count (fun i => p i.succ) + (p (first n)).toNat = _
    rw [count_all (fun i => h i.succ), h (first n)]; rfl

theorem count_clear : ∀ {n : Nat} {p q : Fin n → Bool} (m : Fin n),
    p m = true → q m = false → (∀ k, k ≠ m → q k = p k) →
    count p = count q + 1
  | 0, _, _, m, _, _, _ => m.elim0
  | n + 1, p, q, ⟨0, _⟩, hp, hq, h => by
    have ht : count (fun i => q i.succ) = count (fun i => p i.succ) :=
      count_congr fun i => h i.succ (fun e => Nat.noConfusion (congrArg Fin.val e))
    have hp0 : p (first n) = true := hp
    have hq0 : q (first n) = false := hq
    show count (fun i => p i.succ) + (p (first n)).toNat
       = count (fun i => q i.succ) + (q (first n)).toNat + 1
    rw [ht, hp0, hq0]; rfl
  | n + 1, p, q, ⟨j + 1, hj⟩, hp, hq, h => by
    have h0 : q (first n) = p (first n) :=
      h (first n) (fun e => Nat.noConfusion (congrArg Fin.val e))
    have ih := count_clear (p := fun i => p i.succ) (q := fun i => q i.succ)
      ⟨j, Nat.lt_of_succ_lt_succ hj⟩ hp hq
      (fun k hk => h k.succ (fun e => hk (Fin.succ_inj.mp e)))
    show count (fun i => p i.succ) + (p (first n)).toNat
       = count (fun i => q i.succ) + (q (first n)).toNat + 1
    rw [ih, h0, Nat.add_right_comm]

theorem count_one {p : Fin n → Bool} {m k : Fin n}
    (h1 : count p = 1) (hm : p m = true) (hk : k ≠ m) : p k = false := by
  have h := count_clear (p := p) (q := upd p m false) m hm
    (upd_eq _ _ _) (fun j hj => upd_ne _ _ hj)
  have h0 : count (upd p m false) = 0 := Nat.succ.inj (h.symm.trans h1)
  cases hpk : p k with
  | false => rfl
  | true =>
    have h' := count_clear (p := upd p m false)
      (q := upd (upd p m false) k false) k
      ((upd_ne _ _ hk).trans hpk) (upd_eq _ _ _) (fun j hj => upd_ne _ _ hj)
    exact Nat.noConfusion (h0.symm.trans h')

def pending (s : State n r) (k : Fin n) : Bool :=
  if s.agp k = s.tgp then !s.rep k else true

theorem pending_false {s : State n r} {k : Fin n}
    (ha : s.agp k = s.tgp) (hr : s.rep k = true) : pending s k = false :=
  (ifT ha).trans (congrArg not hr)

theorem of_pending_false {s : State n r} {k : Fin n}
    (h : pending s k = false) : s.agp k = s.tgp ∧ s.rep k = true := by
  by_cases ha : s.agp k = s.tgp
  · refine ⟨ha, ?_⟩
    have h' : (!s.rep k) = false := (ifT ha).symm.trans h
    cases hr : s.rep k with
    | true => rfl
    | false => rw [hr] at h'; exact Bool.noConfusion h'
  · exact Bool.noConfusion ((ifF ha).symm.trans h)

structure Core (home : Fin r → Fin n) (s : State n r) : Prop where
  le     : s.cgp ≤ s.tgp
  succ   : s.tgp ≤ s.cgp + 1
  agp_le : ∀ m, s.agp m ≤ s.tgp
  owe    : ∀ m, s.rep m = false → s.agp m = s.tgp
  watch  : ∀ i, s.watch i = true → s.rep (home i) = false
  idle   : s.cgp = s.tgp → s.pub = none ∧ s.rem = n ∧ ∀ m, pending s m = false
  flight : s.cgp < s.tgp → s.pub = none →
             s.rem = count (pending s) ∧ 1 ≤ s.rem
  last   : ∀ p, s.pub = some p →
             s.cgp < s.tgp ∧ s.rem = n ∧ ∀ m, pending s m = false

theorem owing {home : Fin r → Fin n} {s : State n r} (h : Core home s)
    {m : Fin n} (ho : s.rep m = false) :
    s.cgp < s.tgp ∧ s.pub = none := by
  have no : (∀ k, pending s k = false) → False := fun hall =>
    Bool.noConfusion (ho.symm.trans (of_pending_false (hall m)).2)
  refine ⟨?_, ?_⟩
  · cases Nat.lt_or_eq_of_le h.le with
    | inl l => exact l
    | inr e => exact (no (h.idle e).2.2).elim
  · cases hp : s.pub with
    | none => rfl
    | some p => exact (no (h.last p hp).2.2).elim

theorem core_step {home : Fin r → Fin n} (hn : 1 ≤ n) {s s' : State n r}
    (h : Core home s) (st : Step home s s') : Core home s' := by
  cases st with
  | gpStart m hRun hIdle =>
    have hc : s.cgp = s.tgp := hIdle.symm
    have hi := h.idle hc
    have hlt : s.cgp < s.tgp + 1 := by rw [hc]; exact Nat.lt_succ_self _
    have hrep : ∀ k, s.rep k = true := fun k => (of_pending_false (hi.2.2 k)).2
    have hall : ∀ k, pending { s with
        tgp := s.tgp + 1, toWake := enqueue s.toWake m } k = true :=
      fun k => ifF (Nat.ne_of_lt (Nat.lt_succ_of_le (h.agp_le k)))
    exact {
      le     := Nat.le_of_lt hlt
      succ   := Nat.succ_le_succ (Nat.le_of_eq hIdle)
      agp_le := fun k => Nat.le_succ_of_le (h.agp_le k)
      owe    := fun k hk => Bool.noConfusion ((hrep k).symm.trans hk)
      watch  := h.watch
      idle   := fun e => absurd e (Nat.ne_of_lt hlt)
      flight := fun _ _ => by
        refine ⟨hi.2.1.trans (count_all hall).symm, ?_⟩
        show 1 ≤ s.rem
        rw [hi.2.1]; exact hn
      last   := fun p hp => nomatch (hi.1.symm.trans hp) }
  | gpSnap m hRun hNeed =>
    have hrm : s.rep m = true := by
      cases hr : s.rep m with
      | true => rfl
      | false => exact absurd (h.owe m hr) (Nat.ne_of_lt hNeed)
    have hlt : s.cgp < s.tgp := by
      cases Nat.lt_or_eq_of_le h.le with
      | inl l => exact l
      | inr e =>
        exact absurd (of_pending_false ((h.idle e).2.2 m)).1 (Nat.ne_of_lt hNeed)
    have hnp : s.pub = none := by
      cases hp : s.pub with
      | none => rfl
      | some p =>
        exact absurd (of_pending_false ((h.last p hp).2.2 m)).1
          (Nat.ne_of_lt hNeed)
    have hsame : ∀ k, pending { s with
        agp   := upd s.agp m s.tgp
        rep   := upd s.rep m false
        snap  := fun i => if home i = m then s.qs i else s.snap i
        watch := fun i => if home i = m then s.on i else s.watch i } k
          = pending s k := by
      intro k
      show (if upd s.agp m s.tgp k = s.tgp then !(upd s.rep m false k) else true)
        = pending s k
      by_cases hkm : k = m
      · subst hkm
        rw [upd_eq, upd_eq, ifT rfl]
        exact (ifF (Nat.ne_of_lt hNeed)).symm
      · rw [upd_ne _ _ hkm, upd_ne _ _ hkm]; rfl
    exact {
      le     := h.le
      succ   := h.succ
      agp_le := fun k => by
        show upd s.agp m s.tgp k ≤ s.tgp
        by_cases hkm : k = m
        · subst hkm; rw [upd_eq]; exact Nat.le_refl _
        · rw [upd_ne _ _ hkm]; exact h.agp_le k
      owe    := fun k hk => by
        show upd s.agp m s.tgp k = s.tgp
        change upd s.rep m false k = false at hk
        by_cases hkm : k = m
        · subst hkm; exact upd_eq _ _ _
        · rw [upd_ne _ _ hkm] at hk ⊢; exact h.owe k hk
      watch  := fun i hi => by
        show upd s.rep m false (home i) = false
        change (if home i = m then s.on i else s.watch i) = true at hi
        by_cases him : home i = m
        · rw [him]; exact upd_eq _ _ _
        · rw [ifF him] at hi; rw [upd_ne _ _ him]; exact h.watch i hi
      idle   := fun e => absurd e (Nat.ne_of_lt hlt)
      flight := fun _ _ =>
        ⟨(h.flight hlt hnp).1.trans (count_congr hsame).symm,
         (h.flight hlt hnp).2⟩
      last   := fun p hp => nomatch (hnp.symm.trans hp) }
  | gpPoll i hRun hPass =>
    exact {
      le := h.le, succ := h.succ, agp_le := h.agp_le, owe := h.owe,
      idle := h.idle, flight := h.flight, last := h.last
      watch := fun j hj => by
        change upd s.watch i false j = true at hj
        by_cases hji : j = i
        · subst hji; rw [upd_eq] at hj; exact Bool.noConfusion hj
        · rw [upd_ne _ _ hji] at hj; exact h.watch j hj }
  | reportDec m hRun hAgp hOwe hQuiet hRem =>
    have ho := owing h hOwe
    have hother : ∀ k, k ≠ m → pending { s with
        rem := s.rem - 1, rep := upd s.rep m true } k = pending s k := by
      intro k hkm
      show (if s.agp k = s.tgp then !(upd s.rep m true k) else true) = pending s k
      rw [upd_ne _ _ hkm]; rfl
    have hm : pending s m = true := (ifT hAgp).trans (congrArg not hOwe)
    have hc := count_clear m hm
      (pending_false (s := { s with rem := s.rem - 1, rep := upd s.rep m true })
        hAgp (upd_eq _ _ _)) hother
    exact {
      le := h.le, succ := h.succ, agp_le := h.agp_le
      owe := fun k hk => by
        change upd s.rep m true k = false at hk
        by_cases hkm : k = m
        · subst hkm; exact hAgp
        · rw [upd_ne _ _ hkm] at hk; exact h.owe k hk
      watch := fun i hi => by
        show upd s.rep m true (home i) = false
        have him : home i ≠ m := fun e =>
          Bool.noConfusion ((hQuiet i e).symm.trans hi)
        rw [upd_ne _ _ him]; exact h.watch i hi
      idle := fun e => absurd e (Nat.ne_of_lt ho.1)
      flight := fun _ _ =>
        ⟨congrArg (· - 1) ((h.flight ho.1 ho.2).1.trans hc),
         Nat.sub_le_sub_right (show 2 ≤ s.rem from hRem) 1⟩
      last := fun p hp => nomatch (ho.2.symm.trans hp) }
  | reportLast m hRun hAgp hOwe hQuiet hRem =>
    have ho := owing h hOwe
    have hm : pending s m = true := (ifT hAgp).trans (congrArg not hOwe)
    have h1 : count (pending s) = 1 := (h.flight ho.1 ho.2).1.symm.trans hRem
    have hdone : ∀ k, pending { s with
        rem := n, rep := upd s.rep m true, pub := some m } k = false := by
      intro k
      by_cases hkm : k = m
      · subst hkm; exact pending_false hAgp (upd_eq _ _ _)
      · have hk := of_pending_false (count_one h1 hm hkm)
        exact pending_false hk.1 ((upd_ne _ _ hkm).trans hk.2)
    exact {
      le := h.le, succ := h.succ, agp_le := h.agp_le
      owe := fun k hk => by
        change upd s.rep m true k = false at hk
        by_cases hkm : k = m
        · subst hkm; exact hAgp
        · rw [upd_ne _ _ hkm] at hk; exact h.owe k hk
      watch := fun i hi => by
        show upd s.rep m true (home i) = false
        have him : home i ≠ m := fun e =>
          Bool.noConfusion ((hQuiet i e).symm.trans hi)
        rw [upd_ne _ _ him]; exact h.watch i hi
      idle := fun e => absurd e (Nat.ne_of_lt ho.1)
      flight := fun _ e => nomatch e
      last := fun _ _ => ⟨ho.1, rfl, hdone⟩ }
  | publish m hp =>
    have hl := h.last m hp
    have ha : s.agp m = s.tgp := (of_pending_false (hl.2.2 m)).1
    exact {
      le := h.agp_le m
      succ := by
        show s.tgp ≤ s.agp m + 1
        rw [ha]; exact Nat.le_succ _
      agp_le := h.agp_le, owe := h.owe, watch := h.watch
      idle := fun _ => ⟨rfl, hl.2.1, hl.2.2⟩
      flight := fun e => by
        change s.agp m < s.tgp at e
        exact absurd ha (Nat.ne_of_lt e)
      last := fun _ e => nomatch e }
  | _ => cases h; constructor <;> assumption

structure Sleep (s : State n r) : Prop where
  armed  : ∀ k, s.ph k ≠ .run → s.evSleep k = true
  clean  : ∀ k, s.ph k ≠ .run → s.timed k = false → s.rep k = true
  wakeup : ∀ k, s.ph k = .blocked → s.timed k = false →
             s.agp k = s.tgp ∨ (∃ m, s.toWake m k = true) ∨ s.signal k = true

theorem sleep_to_run {s : State n r} (h : Sleep s) (m : Fin n)
    (sig : Fin n → Bool) (hsig : ∀ k, k ≠ m → sig k = s.signal k) :
    Sleep { s with
      ph := upd s.ph m .run, evSleep := upd s.evSleep m false, signal := sig } := by
  have other : ∀ k, upd s.ph m .run k ≠ .run → k ≠ m := fun k hk e =>
    hk (by rw [e]; exact upd_eq _ _ _)
  refine ⟨fun k hk => ?_, fun k hk ht => ?_, fun k hk ht => ?_⟩
  · have hkm := other k hk
    change upd s.ph m .run k ≠ .run at hk
    show upd s.evSleep m false k = true
    rw [upd_ne _ _ hkm] at hk ⊢; exact h.armed k hk
  · have hkm := other k hk
    change upd s.ph m .run k ≠ .run at hk
    rw [upd_ne _ _ hkm] at hk; exact h.clean k hk ht
  · change upd s.ph m .run k = .blocked at hk
    have hkm := other k (by rw [hk]; exact fun e => Phase.noConfusion e)
    rw [upd_ne _ _ hkm] at hk
    show s.agp k = s.tgp ∨ (∃ a, s.toWake a k = true) ∨ sig k = true
    rw [hsig k hkm]; exact h.wakeup k hk ht

theorem enqueue_keeps (t : Fin n → Fin n → Bool) (m a b : Fin n)
    (h : t a b = true) : enqueue t m a b = true := by
  unfold enqueue
  by_cases ha : a = m
  · rw [ifT ha]
    by_cases hb : b = m
    · rw [ifT hb]; exact h
    · rw [ifF hb]
  · rw [ifF ha]; exact h

theorem or_true_of {a b : Bool} (h : b = true) : (a || b) = true := by
  rw [h]; cases a <;> rfl

theorem sleep_step {home : Fin r → Fin n} {s s' : State n r}
    (h : Sleep s) (st : Step home s s') : Sleep s' := by
  cases st with
  | extWake k0 =>
    refine ⟨h.armed, h.clean, fun k hk ht => ?_⟩
    show s.agp k = s.tgp ∨ (∃ a, s.toWake a k = true) ∨
      upd s.signal k0 (s.signal k0 || s.evSleep k0) k = true
    by_cases hkk : k = k0
    · subst hkk
      refine Or.inr (Or.inr ((upd_eq _ _ _).trans (or_true_of ?_)))
      exact h.armed k (by rw [hk]; exact fun e => Phase.noConfusion e)
    · rw [upd_ne _ _ hkk]; exact h.wakeup k hk ht
  | wake m0 k0 hw =>
    refine ⟨h.armed, h.clean, fun k hk ht => ?_⟩
    show s.agp k = s.tgp ∨
      (∃ a, upd s.toWake m0 (upd (s.toWake m0) k0 false) a k = true) ∨
      upd s.signal k0 (s.signal k0 || s.evSleep k0) k = true
    by_cases hkk : k = k0
    · subst hkk
      refine Or.inr (Or.inr ((upd_eq _ _ _).trans (or_true_of ?_)))
      exact h.armed k (by rw [hk]; exact fun e => Phase.noConfusion e)
    · rw [upd_ne _ _ hkk]
      cases h.wakeup k hk ht with
      | inl a => exact Or.inl a
      | inr b =>
        cases b with
        | inr sg => exact Or.inr (Or.inr sg)
        | inl ex =>
          obtain ⟨a, ha⟩ := ex
          refine Or.inr (Or.inl ⟨a, ?_⟩)
          by_cases ham : a = m0
          · subst ham; rw [upd_eq, upd_ne _ _ hkk]; exact ha
          · rw [upd_ne _ _ ham]; exact ha
  | gpStart m hRun hIdle =>
    refine ⟨h.armed, h.clean, fun k hk _ => Or.inr (Or.inl ⟨m, ?_⟩)⟩
    have hkm : k ≠ m := fun e =>
      Phase.noConfusion (hRun.symm.trans (e ▸ hk))
    show enqueue s.toWake m m k = true
    unfold enqueue
    rw [ifT rfl, ifF hkm]
  | gpSnap m hRun hNeed =>
    have other : ∀ k, s.ph k ≠ .run → k ≠ m := fun k hk e =>
      hk (by rw [e]; exact hRun)
    refine ⟨h.armed, fun k hk ht => ?_, fun k hk ht => ?_⟩
    · show upd s.rep m false k = true
      rw [upd_ne _ _ (other k hk)]; exact h.clean k hk ht
    · have hkm := other k (by rw [hk]; exact fun e => Phase.noConfusion e)
      show upd s.agp m s.tgp k = s.tgp ∨ _
      rw [upd_ne _ _ hkm]; exact h.wakeup k hk ht
  | reportDec m hRun hAgp hOwe hQuiet hRem =>
    refine ⟨h.armed, fun k hk ht => ?_, h.wakeup⟩
    show upd s.rep m true k = true
    have hkm : k ≠ m := fun e => hk (by rw [e]; exact hRun)
    rw [upd_ne _ _ hkm]; exact h.clean k hk ht
  | reportLast m hRun hAgp hOwe hQuiet hRem =>
    refine ⟨h.armed, fun k hk ht => ?_, h.wakeup⟩
    show upd s.rep m true k = true
    have hkm : k ≠ m := fun e => hk (by rw [e]; exact hRun)
    rw [upd_ne _ _ hkm]; exact h.clean k hk ht
  | publish m hp =>
    refine ⟨h.armed, h.clean, fun k hk ht => ?_⟩
    cases h.wakeup k hk ht with
    | inl a => exact Or.inl a
    | inr b =>
      cases b with
      | inr sg => exact Or.inr (Or.inr sg)
      | inl ex =>
        obtain ⟨a, ha⟩ := ex
        exact Or.inr (Or.inl ⟨a, enqueue_keeps _ _ _ _ ha⟩)
  | arm m t hRun hNoEv hIdle =>
    refine ⟨fun k hk => ?_, fun k hk ht => ?_, fun k hk ht => ?_⟩
    · show upd s.evSleep m true k = true
      change upd s.ph m .armed k ≠ .run at hk
      by_cases hkm : k = m
      · subst hkm; exact upd_eq _ _ _
      · rw [upd_ne _ _ hkm] at hk ⊢; exact h.armed k hk
    · change upd s.ph m .armed k ≠ .run at hk
      change upd s.timed m t k = false at ht
      by_cases hkm : k = m
      · subst hkm; rw [upd_eq] at ht; exact hIdle ht
      · rw [upd_ne _ _ hkm] at hk ht; exact h.clean k hk ht
    · change upd s.ph m .armed k = .blocked at hk
      change upd s.timed m t k = false at ht
      by_cases hkm : k = m
      · subst hkm; rw [upd_eq] at hk; exact Phase.noConfusion hk
      · rw [upd_ne _ _ hkm] at hk ht; exact h.wakeup k hk ht
  | block m ha hSync =>
    have back : ∀ k, upd s.ph m .blocked k ≠ .run → s.ph k ≠ .run := by
      intro k hk
      by_cases hkm : k = m
      · subst hkm; rw [ha]; exact fun e => Phase.noConfusion e
      · rw [upd_ne _ _ hkm] at hk; exact hk
    refine ⟨fun k hk => h.armed k (back k hk),
      fun k hk ht => h.clean k (back k hk) ht, fun k hk ht => ?_⟩
    change upd s.ph m .blocked k = .blocked at hk
    by_cases hkm : k = m
    · subst hkm; exact Or.inl hSync
    · rw [upd_ne _ _ hkm] at hk; exact h.wakeup k hk ht
  | abort m ha => exact sleep_to_run h m s.signal (fun _ _ => rfl)
  | resume m hb => exact sleep_to_run h m s.signal (fun _ _ => rfl)
  | deliver m hs hl =>
    exact sleep_to_run h m (upd s.signal m false) (fun _ hk => upd_ne _ _ hk)
  | _ => cases h; constructor <;> assumption

def Blocking (home : Fin r → Fin n) (s : State n r) (i : Fin r) : Prop :=
  s.agp (home i) < s.tgp ∨
  (s.watch i = true ∧ s.snap i = s.qs i ∧ s.rep (home i) = false)

structure Obj (home : Fin r → Fin n) (s : State n r) : Prop where
  fresh : s.retired = false → s.stamp = none ∧ ∀ i, s.holds i = false
  on    : ∀ i, s.holds i = true → s.on i = true
  bound : ∀ g, s.stamp = some g → g ≤ s.tgp + 1
  guard : ∀ g, s.stamp = some g → g ≤ s.tgp → ∀ i, s.holds i = true →
            g = s.tgp ∧ Blocking home s i

theorem not_blocking {home : Fin r → Fin n} {s : State n r} {i : Fin r}
    (hd : pending s (home i) = false) : ¬ Blocking home s i := by
  have d := of_pending_false hd
  intro b
  cases b with
  | inl l => exact absurd d.1 (Nat.ne_of_lt l)
  | inr w => exact Bool.noConfusion (w.2.2.symm.trans d.2)

theorem holds_after {f : Fin r → Bool} {i j : Fin r}
    (h : upd f i false j = true) : j ≠ i ∧ f j = true := by
  by_cases hji : j = i
  · subst hji; rw [upd_eq] at h; exact Bool.noConfusion h
  · rw [upd_ne _ _ hji] at h; exact ⟨hji, h⟩

theorem obj_report {home : Fin r → Fin n} {s : State n r} (h : Obj home s)
    (m : Fin n)
    (hQuiet : ∀ i, home i = m → s.watch i = false) :
    ∀ g, s.stamp = some g → g ≤ s.tgp → ∀ i, s.holds i = true →
      g = s.tgp ∧ Blocking home { s with rep := upd s.rep m true } i := by
  intro g hg hle i hi
  have old := h.guard g hg hle i hi
  refine ⟨old.1, ?_⟩
  cases old.2 with
  | inl l => exact Or.inl l
  | inr w =>
    have him : home i ≠ m := fun e =>
      Bool.noConfusion ((hQuiet i e).symm.trans w.1)
    exact Or.inr ⟨w.1, w.2.1, (upd_ne _ _ him).trans w.2.2⟩

theorem obj_step {home : Fin r → Fin n} {s s' : State n r}
    (hc : Core home s) (h : Obj home s) (st : Step home s s') : Obj home s' := by
  cases st with
  | gpStart m hRun hIdle =>
    have hd := (hc.idle hIdle.symm).2.2
    refine ⟨h.fresh, h.on, fun g hg => Nat.le_succ_of_le (h.bound g hg),
      fun g hg _ i hi => ?_⟩
    have hb : g ≤ s.tgp + 1 := h.bound g hg
    cases Nat.lt_or_eq_of_le hb with
    | inl l =>
      have old := h.guard g hg (Nat.le_of_lt_succ l) i hi
      exact absurd old.2 (not_blocking (hd (home i)))
    | inr e =>
      exact ⟨e, Or.inl (Nat.lt_succ_of_le (hc.agp_le (home i)))⟩
  | gpSnap m hRun hNeed =>
    refine ⟨h.fresh, h.on, h.bound, fun g hg hle i hi => ?_⟩
    have old := h.guard g hg hle i hi
    refine ⟨old.1, ?_⟩
    by_cases him : home i = m
    · refine Or.inr ⟨?_, ?_, ?_⟩
      · exact (ifT him).trans (h.on i hi)
      · exact ifT him
      · show upd s.rep m false (home i) = false
        rw [him]; exact upd_eq _ _ _
    · cases old.2 with
      | inl l =>
        refine Or.inl ?_
        show upd s.agp m s.tgp (home i) < s.tgp
        rw [upd_ne _ _ him]; exact l
      | inr w =>
        refine Or.inr ⟨(ifF him).trans w.1, (ifF him).trans w.2.1, ?_⟩
        exact (upd_ne _ _ him).trans w.2.2
  | gpPoll j hRun hPass =>
    refine ⟨h.fresh, h.on, h.bound, fun g hg hle i hi => ?_⟩
    have old := h.guard g hg hle i hi
    refine ⟨old.1, ?_⟩
    cases old.2 with
    | inl l => exact Or.inl l
    | inr w =>
      have hij : i ≠ j := by
        intro e
        subst e
        cases hPass with
        | inl moved => exact moved w.2.1.symm
        | inr off => exact Bool.noConfusion (off.symm.trans (h.on i hi))
      exact Or.inr ⟨(upd_ne _ _ hij).trans w.1, w.2⟩
  | reportDec m hRun hAgp hOwe hQuiet hRem =>
    exact ⟨h.fresh, h.on, h.bound, obj_report h m hQuiet⟩
  | reportLast m hRun hAgp hOwe hQuiet hRem =>
    exact ⟨h.fresh, h.on, h.bound, obj_report h m hQuiet⟩
  | quiesce j =>
    refine ⟨fun e => ⟨(h.fresh e).1, fun i => ?_⟩,
      fun i hi => h.on i (holds_after hi).2, h.bound, fun g hg hle i hi => ?_⟩
    · show upd s.holds j false i = false
      by_cases hij : i = j
      · subst hij; exact upd_eq _ _ _
      · rw [upd_ne _ _ hij]; exact (h.fresh e).2 i
    · have hh := holds_after hi
      have old := h.guard g hg hle i hh.2
      refine ⟨old.1, ?_⟩
      cases old.2 with
      | inl l => exact Or.inl l
      | inr w =>
        exact Or.inr ⟨w.1, w.2.1.trans (upd_ne _ _ hh.1).symm, w.2.2⟩
  | offline j =>
    refine ⟨fun e => ⟨(h.fresh e).1, fun i => ?_⟩, fun i hi => ?_, h.bound,
      fun g hg hle i hi => ?_⟩
    · show upd s.holds j false i = false
      by_cases hij : i = j
      · subst hij; exact upd_eq _ _ _
      · rw [upd_ne _ _ hij]; exact (h.fresh e).2 i
    · have hh := holds_after hi
      show upd s.on j false i = true
      rw [upd_ne _ _ hh.1]; exact h.on i hh.2
    · have hh := holds_after hi
      have old := h.guard g hg hle i hh.2
      refine ⟨old.1, ?_⟩
      cases old.2 with
      | inl l => exact Or.inl l
      | inr w =>
        exact Or.inr ⟨w.1, w.2.1.trans (upd_ne _ _ hh.1).symm, w.2.2⟩
  | online j =>
    refine ⟨h.fresh, fun i hi => ?_, h.bound, h.guard⟩
    show upd s.on j true i = true
    by_cases hij : i = j
    · subst hij; exact upd_eq _ _ _
    · rw [upd_ne _ _ hij]; exact h.on i hi
  | register j hoff =>
    refine ⟨h.fresh, fun i hi => ?_, h.bound, fun g hg hle i hi => ?_⟩
    · show upd s.on j true i = true
      by_cases hij : i = j
      · subst hij; exact upd_eq _ _ _
      · rw [upd_ne _ _ hij]; exact h.on i hi
    · have hij : i ≠ j := fun e =>
        Bool.noConfusion (hoff.symm.trans (e ▸ h.on i hi))
      have old := h.guard g hg hle i hi
      refine ⟨old.1, ?_⟩
      cases old.2 with
      | inl l => exact Or.inl l
      | inr w =>
        exact Or.inr ⟨w.1, w.2.1.trans (upd_ne _ _ hij).symm, w.2.2⟩
  | retire hr =>
    have hs := (h.fresh hr).1
    exact ⟨fun e => Bool.noConfusion e, fun _ hi => hi,
      fun g hg => (nomatch (hs.symm.trans hg)),
      fun g hg => (nomatch (hs.symm.trans hg))⟩
  | doStamp hr hNew =>
    refine ⟨fun e => Bool.noConfusion (hr.symm.trans e), h.on,
      fun g hg => ?_, fun g hg hle => ?_⟩
    · cases hg; exact Nat.le_refl _
    · cases hg; exact absurd hle (Nat.not_succ_le_self _)
  | _ => cases h; constructor <;> assumption

theorem invariants {home : Fin r → Fin n} (hn : 1 ≤ n) {s : State n r}
    (hr : Reachable home s) : Core home s ∧ Sleep s ∧ Obj home s := by
  induction hr with
  | init =>
    refine ⟨?_, ?_, ?_⟩
    · exact {
        le     := Nat.le_refl 0
        succ   := Nat.le_succ 0
        agp_le := fun _ => Nat.le_refl 0
        owe    := fun _ e => Bool.noConfusion e
        watch  := fun _ e => Bool.noConfusion e
        idle   := fun _ => ⟨rfl, rfl, fun _ => rfl⟩
        flight := fun l => absurd l (Nat.lt_irrefl 0)
        last   := fun _ e => nomatch e }
    · exact ⟨fun _ e => absurd rfl e, fun _ e => absurd rfl e,
        fun _ e => Phase.noConfusion e⟩
    · exact ⟨fun _ => ⟨rfl, fun _ => rfl⟩, fun _ e => Bool.noConfusion e,
        fun _ e => (nomatch e), fun _ e => (nomatch e)⟩
  | step _ st ih =>
    exact ⟨core_step hn ih.1 st, sleep_step ih.2.1 st,
      obj_step ih.1 ih.2.2 st⟩

/-- Grace-period safety: when `slab->gp ≤ cgp`, no reader still holds a reference. -/
theorem reclaim_safe {home : Fin r → Fin n} (hn : 1 ≤ n) {s : State n r}
    (hr : Reachable home s) {g : Nat} (hg : s.stamp = some g) (hle : g ≤ s.cgp)
    (i : Fin r) : s.holds i = false := by
  have inv := invariants hn hr
  cases hi : s.holds i with
  | false => rfl
  | true =>
    have old := inv.2.2.guard g hg (Nat.le_trans hle inv.1.le) i hi
    have e : s.cgp = s.tgp := Nat.le_antisymm inv.1.le (old.1 ▸ hle)
    exact absurd old.2 (not_blocking ((inv.1.idle e).2.2 (home i)))

/-- No lost wakeup: an untimed blocked monitor that is still pending has a wakeup in flight. -/
theorem no_lost_wakeup {home : Fin r → Fin n} (hn : 1 ≤ n) {s : State n r}
    (hr : Reachable home s) (k : Fin n) (hb : s.ph k = .blocked)
    (ht : s.timed k = false) (hp : pending s k = true) :
    (∃ m, s.toWake m k = true) ∨ s.signal k = true := by
  have inv := invariants hn hr
  have hrep : s.rep k = true :=
    inv.2.1.clean k (by rw [hb]; exact fun e => Phase.noConfusion e) ht
  cases inv.2.1.wakeup k hb ht with
  | inl a => exact Bool.noConfusion (hp.symm.trans (pending_false a hrep))
  | inr w => exact w

/-- Non-vacuity witness: a reachable state satisfying the reclaim condition. -/
theorem reclaim_reachable :
    ∃ s : State 1 1, Reachable (fun _ => first 0) s ∧
      s.stamp = some 1 ∧ 1 ≤ s.cgp := by
  have h0 : Reachable (fun _ : Fin 1 => first 0) (init 1 1) := .init
  have h1 := h0.step (.online _ (first 0))
  have h2 := h1.step (.retire _ rfl)
  have h3 := h2.step (.doStamp _ rfl rfl)
  have h4 := h3.step (.gpStart _ (first 0) rfl rfl)
  have h5 := h4.step (.gpSnap _ (first 0) rfl (Nat.zero_lt_succ 0))
  have h6 := h5.step (.quiesce _ (first 0))
  have h7 := h6.step (.gpPoll _ (first 0) rfl
    (Or.inl (fun e => Nat.noConfusion e)))
  have one : ∀ i : Fin 1, i = first 0 := fun i => match i with
    | ⟨0, _⟩ => rfl
    | ⟨k + 1, h⟩ => absurd (Nat.lt_of_succ_lt_succ h) (Nat.not_lt_zero k)
  have h8 := h7.step (.reportLast _ (first 0) rfl rfl rfl
    (fun i _ => by rw [one i]; rfl) rfl)
  have h9 := h8.step (.publish _ (first 0) rfl)
  exact ⟨_, h9, rfl, Nat.le_refl 1⟩

end Quorum

/-! ## 2. Hazard-Pointer Scanner Safety -/

namespace Hazard

structure State where
  slot : Nat → Bool
  pos  : Nat
  seen : Bool

/-- Transitions over `n` slots. When `up = true`, pins may only be copied to equal or higher slots. -/
inductive Step (n : Nat) (up : Bool) : State → State → Prop where
  | scan (s : State) (h : s.pos < n) :
      Step n up s { s with pos := s.pos + 1, seen := s.seen || s.slot s.pos }
  | copy (s : State) (i j : Nat) (hi : s.slot i = true) (hj : j < n)
      (order : up = true → i ≤ j) :
      Step n up s { s with slot := upd s.slot j true }
  | clear (s : State) (i k : Nat) (hk : s.slot k = true) (ne : k ≠ i)
      (hkn : k < n) :
      Step n up s { s with slot := upd s.slot i false }

inductive Reach (n : Nat) (up : Bool) (s0 : State) : State → Prop where
  | refl : Reach n up s0 s0
  | step {s s'} : Reach n up s0 s → Step n up s s' → Reach n up s0 s'

structure Inv (n : Nat) (s : State) : Prop where
  behind : s.seen = false → ∀ k, k < s.pos → s.slot k = false
  held   : ∃ k, k < n ∧ s.slot k = true

theorem inv_step {n : Nat} {s s' : State} (h : Inv n s)
    (st : Step n true s s') : Inv n s' := by
  cases st with
  | scan hp =>
    refine ⟨fun hs k hk => ?_, h.held⟩
    change (s.seen || s.slot s.pos) = false at hs
    change k < s.pos + 1 at hk
    have a : s.seen = false ∧ s.slot s.pos = false := by
      revert hs
      cases s.seen <;> cases s.slot s.pos <;> intro e
      · exact ⟨rfl, rfl⟩
      · exact Bool.noConfusion e
      · exact Bool.noConfusion e
      · exact Bool.noConfusion e
    cases Nat.lt_or_eq_of_le (Nat.le_of_lt_succ hk) with
    | inl lt => exact h.behind a.1 k lt
    | inr e => subst e; exact a.2
  | copy i j hi hj order =>
    refine ⟨fun hs k hk => ?_, ⟨j, hj, upd_eq _ _ _⟩⟩
    have old := h.behind hs
    have ne : k ≠ j := by
      intro e
      subst e
      have low : i < s.pos := Nat.lt_of_le_of_lt (order rfl) hk
      exact Bool.noConfusion ((old i low).symm.trans hi)
    show upd s.slot j true k = false
    rw [upd_ne _ _ ne]; exact old k hk
  | clear i k hk ne hkn =>
    refine ⟨fun hs m hm => ?_, ⟨k, hkn, (upd_ne _ _ ne).trans hk⟩⟩
    show upd s.slot i false m = false
    by_cases e : m = i
    · subst e; exact upd_eq _ _ _
    · rw [upd_ne _ _ e]; exact h.behind hs m hm

theorem reach_inv {n : Nat} {s0 s : State} (start : s0.pos = 0)
    (pinned : ∃ k, k < n ∧ s0.slot k = true) (r : Reach n true s0 s) :
    Inv n s := by
  induction r with
  | refl =>
    refine ⟨fun _ k hk => ?_, pinned⟩
    rw [start] at hk; exact absurd hk (Nat.not_lt_zero k)
  | step _ st ih => exact inv_step ih st

/-- A pinned pointer is always observed if protection only moves to equal or higher slots. -/
theorem pinned_is_seen {n : Nat} {s0 s : State}
    (start : s0.pos = 0) (pinned : ∃ k, k < n ∧ s0.slot k = true)
    (r : Reach n true s0 s) (done : s.pos = n) : s.seen = true := by
  have inv := reach_inv start pinned r
  cases hs : s.seen with
  | true => rfl
  | false =>
    obtain ⟨k, hk, hslot⟩ := inv.held
    rw [← done] at hk
    exact Bool.noConfusion ((inv.behind hs k hk).symm.trans hslot)

/-- Counterexample: moving a pin to a lower slot allows a scan to miss it. -/
theorem downward_move_missed :
    ∃ s0 s : State, s0.pos = 0 ∧ (∃ k, k < 2 ∧ s0.slot k = true) ∧
      Reach 2 false s0 s ∧ s.pos = 2 ∧ s.seen = false ∧ s.slot 0 = true := by
  let s0 : State := { slot := fun k => Nat.beq k 1, pos := 0, seen := false }
  have r0 : Reach 2 false s0 s0 := .refl
  have r1 := r0.step (.scan _ (Nat.zero_lt_succ 1))
  have r2 := r1.step (.copy _ 1 0 rfl (Nat.zero_lt_succ 1)
    (fun e => Bool.noConfusion e))
  have r3 := r2.step (.clear _ 1 0 rfl (fun e => Nat.noConfusion e)
    (Nat.zero_lt_succ 1))
  have r4 := r3.step (.scan _ (Nat.lt_succ_self 1))
  exact ⟨s0, _, rfl, ⟨1, Nat.lt_succ_self 1, rfl⟩, r4, rfl, rfl, rfl⟩

/-- State for the distributed checked scanner with per-slot generation counters (`hzgen`). -/
structure CState where
  slot  : Nat → Bool
  pos   : Nat
  seen  : Bool
  gen   : Nat → Nat
  snap  : Nat → Nat
  armed : Option Nat

inductive CStep (n : Nat) : CState → CState → Prop where
  | restart (s : CState) :
      CStep n s { s with pos := 0, seen := false, snap := s.gen }
  | scan (s : CState) (h : s.pos < n) :
      CStep n s { s with pos := s.pos + 1, seen := s.seen || s.slot s.pos }
  | copy (s : CState) (i j : Nat) (idle : s.armed = none)
      (hi : s.slot i = true) (hj : j < n) :
      CStep n s { s with slot := upd s.slot j true }
  | announce (s : CState) (i : Nat) (bump : Bool) (idle : s.armed = none)
      (hin : i < n)
      (still : ∃ k, k ≠ i ∧ k < n ∧ s.slot k = true)
      (quiet : bump = false → ∃ k, i < k ∧ k < n ∧ s.slot k = true) :
      CStep n s { s with
        armed := some i
        gen   := if bump then upd s.gen i (s.gen i + 1) else s.gen }
  | remove (s : CState) (i : Nat) (h : s.armed = some i) :
      CStep n s { s with slot := upd s.slot i false, armed := none }

inductive CReach (n : Nat) (s0 : CState) : CState → Prop where
  | refl : CReach n s0 s0
  | step {s s'} : CReach n s0 s → CStep n s s' → CReach n s0 s'

structure CInv (n : Nat) (s : CState) : Prop where
  mono : ∀ k, s.snap k ≤ s.gen k
  held : ∃ k, k < n ∧ s.slot k = true ∧ s.armed ≠ some k
  scan : (∀ k, k < n → s.gen k = s.snap k) → s.seen = true ∨
           ∃ k, s.pos ≤ k ∧ k < n ∧ s.slot k = true ∧ s.armed ≠ some k

theorem none_ne_some (k : Nat) : (none : Option Nat) ≠ some k :=
  fun e => nomatch e

theorem cinv_step {n : Nat} {s s' : CState} (h : CInv n s)
    (st : CStep n s s') : CInv n s' := by
  cases st with
  | restart =>
    refine ⟨fun k => Nat.le_refl _, h.held, fun _ => Or.inr ?_⟩
    obtain ⟨k, hk⟩ := h.held
    exact ⟨k, Nat.zero_le k, hk⟩
  | scan hp =>
    refine ⟨h.mono, h.held, fun hd => ?_⟩
    change (s.seen || s.slot s.pos) = true ∨
      ∃ k, s.pos + 1 ≤ k ∧ k < n ∧ s.slot k = true ∧ s.armed ≠ some k
    cases h.scan hd with
    | inl a => exact Or.inl (by rw [a]; rfl)
    | inr b =>
      obtain ⟨k, hle, hkn, hs, ha⟩ := b
      cases Nat.lt_or_eq_of_le hle with
      | inl lt => exact Or.inr ⟨k, lt, hkn, hs, ha⟩
      | inr e =>
        refine Or.inl ?_
        rw [e, hs]; cases s.seen <;> rfl
  | copy i j idle hi hj =>
    have na : ∀ k, s.armed ≠ some k := fun k => by
      rw [idle]; exact none_ne_some k
    have keep : ∀ k, s.slot k = true → upd s.slot j true k = true := by
      intro k hk
      cases Nat.decEq k j with
      | isTrue e => subst e; exact upd_eq _ _ _
      | isFalse ne => rw [upd_ne _ _ ne]; exact hk
    refine ⟨h.mono, ⟨j, hj, upd_eq _ _ _, na j⟩, fun hd => ?_⟩
    cases h.scan hd with
    | inl a => exact Or.inl a
    | inr b =>
      obtain ⟨k, hle, hkn, hs, ha⟩ := b
      exact Or.inr ⟨k, hle, hkn, keep k hs, ha⟩
  | announce i bump idle hin still quiet =>
    have other : ∀ k, k ≠ i → some i ≠ some k := fun k ne e =>
      ne (Option.some.inj e).symm
    refine ⟨?_, ?_, fun hd => ?_⟩
    · intro k
      cases bump with
      | false => exact h.mono k
      | true =>
        show s.snap k ≤ upd s.gen i (s.gen i + 1) k
        cases Nat.decEq k i with
        | isTrue e =>
          subst e; rw [upd_eq]; exact Nat.le_succ_of_le (h.mono k)
        | isFalse ne =>
          rw [upd_ne _ _ ne]; exact h.mono k
    · obtain ⟨k, ne, hkn, hs⟩ := still
      exact ⟨k, hkn, hs, other k ne⟩
    · cases bump with
      | true =>
        have hi : upd s.gen i (s.gen i + 1) i = s.snap i := hd i hin
        rw [upd_eq] at hi
        exact absurd (hi ▸ h.mono i) (Nat.not_succ_le_self _)
      | false =>
        cases h.scan hd with
        | inl a => exact Or.inl a
        | inr b =>
          obtain ⟨w, hle, hwn, hs, _⟩ := b
          refine Or.inr ?_
          cases Nat.decEq w i with
          | isFalse ne => exact ⟨w, hle, hwn, hs, other w ne⟩
          | isTrue e =>
            obtain ⟨k, gt, hkn, hk⟩ := quiet rfl
            exact ⟨k, Nat.le_of_lt (Nat.lt_of_le_of_lt (e ▸ hle) gt), hkn, hk,
              other k (Nat.ne_of_gt gt)⟩
  | remove i ha =>
    have keep : ∀ k, s.slot k = true → s.armed ≠ some k →
        upd s.slot i false k = true := by
      intro k hk ne
      have ki : k ≠ i := fun e => ne (by rw [e]; exact ha)
      rw [upd_ne _ _ ki]; exact hk
    refine ⟨h.mono, ?_, fun hd => ?_⟩
    · obtain ⟨k, hkn, hs, ne⟩ := h.held
      exact ⟨k, hkn, keep k hs ne, none_ne_some k⟩
    · cases h.scan hd with
      | inl a => exact Or.inl a
      | inr b =>
        obtain ⟨k, hle, hkn, hs, ne⟩ := b
        exact Or.inr ⟨k, hle, hkn, keep k hs ne, none_ne_some k⟩

theorem creach_inv {n : Nat} {s0 s : CState}
    (start : s0.pos = 0) (idle : s0.armed = none)
    (hmono : ∀ k, s0.snap k ≤ s0.gen k)
    (pinned : ∃ k, k < n ∧ s0.slot k = true) (r : CReach n s0 s) :
    CInv n s := by
  induction r with
  | refl =>
    obtain ⟨k, hkn, hs⟩ := pinned
    have na : s0.armed ≠ some k := by rw [idle]; exact none_ne_some k
    exact ⟨hmono, ⟨k, hkn, hs, na⟩,
      fun _ => Or.inr ⟨k, start ▸ Nat.zero_le k, hkn, hs, na⟩⟩
  | step _ st ih => exact cinv_step ih st

/-- A completed scan with unchanged per-slot generation counters must have observed the pin. -/
theorem checked_scan_safe {n : Nat} {s0 s : CState}
    (start : s0.pos = 0) (idle : s0.armed = none)
    (hmono : ∀ k, s0.snap k ≤ s0.gen k)
    (pinned : ∃ k, k < n ∧ s0.slot k = true)
    (r : CReach n s0 s) (done : s.pos = n)
    (clean : ∀ k, k < n → s.gen k = s.snap k) :
    s.seen = true := by
  cases (creach_inv start idle hmono pinned r).scan clean with
  | inl a => exact a
  | inr b =>
    obtain ⟨k, hle, hkn, _⟩ := b
    rw [done] at hle
    exact absurd hkn (Nat.not_lt_of_le hle)

end Hazard

/-! ## 3. Weak-Memory Reader/Monitor and Hazard-Pointer Ordering -/

namespace Weak

structure Run where
  isQs     : Nat → Prop
  isOn     : Nat → Prop
  isOff    : Nat → Prop
  w        : Nat
  l        : Nat
  a        : Nat
  cut      : Nat
  wl       : w < l
  la       : l ≤ a
  online   : isOn w
  noQs     : ∀ p, isQs p → l ≤ p → p ≤ a → False
  noOff    : ∀ p, isOff p → w ≤ p → p ≤ a → False
  distinct : ∀ p, isOn p → isOff p → False
  before   : l < cut

/-- If `gpsnap` or `gppoll` reads `on == 0` from store `p`, then `p` is after the last access `a`. -/
theorem off_is_late (x : Run) (p : Nat) (hp : x.isOff p)
    (coh : ∀ q, x.isOn q → q < x.cut → q ≤ p) : x.a < p := by
  have hw : x.w ≤ p :=
    coh x.w x.online (Nat.lt_trans x.wl x.before)
  cases Nat.lt_or_ge x.a p with
  | inl h => exact h
  | inr h => exact (x.noOff p hp hw h).elim

/-- If `gpsnap` reads `qs` from `s` and a later `gppoll` reads a distinct `p`, then `a < p`. -/
theorem moved_is_late (x : Run) (s p : Nat) (hp : x.isQs p)
    (snapCoh : ∀ q, x.isQs q → q < x.cut → q ≤ s)
    (readRead : s ≤ p)
    (moved : p ≠ s) : x.a < p := by
  cases Nat.lt_or_ge x.a p with
  | inl h => exact h
  | inr h =>
    cases Nat.lt_or_ge p x.l with
    | inl early =>
      have : p ≤ s := snapCoh p hp (Nat.lt_trans early x.before)
      exact (moved (Nat.le_antisymm this readRead)).elim
    | inr inside => exact (x.noQs p hp inside h).elim

/-- Hazard-pointer execution trace under weak memory with `smpmb()` landing at `cut`. -/
structure HzRun where
  isPin   : Nat → Prop
  isUnpin : Nat → Prop
  pin     : Nat
  a       : Nat
  cut     : Nat
  pa      : pin ≤ a
  pinned  : isPin pin
  noUnpin : ∀ q, isUnpin q → pin ≤ q → q ≤ a → False
  before  : pin < cut

/-- If `hzgather` reads an unpin store `q` after `smpmb()`, then the last access `a` precedes `q`. -/
theorem hazard_is_seen (x : HzRun) (q : Nat) (hq : x.isUnpin q)
    (coh : ∀ t, x.isPin t → t < x.cut → t ≤ q) : x.a < q := by
  have hp : x.pin ≤ q := coh x.pin x.pinned x.before
  cases Nat.lt_or_ge x.a q with
  | inl h => exact h
  | inr h => exact (x.noUnpin q hq hp h).elim

/-- Satisfiability witness for `Run`. -/
def exampleRun : Run where
  isQs     := fun p => p = 2
  isOn     := fun p => p = 0
  isOff    := fun _ => False
  w        := 0
  l        := 1
  a        := 1
  cut      := 2
  wl       := Nat.zero_lt_succ 0
  la       := Nat.le_refl 1
  online   := rfl
  noQs     := fun p hp _ h => by subst hp; exact Nat.not_succ_le_self 1 h
  noOff    := fun _ h => h.elim
  distinct := fun _ _ h => h
  before   := Nat.le_refl 2

/-- Axiomatic weak-memory execution over event IDs. -/
structure Exec (E : Type) where
  sb : E → E → Prop
  sw : E → E → Prop

/-- Happens-before relation: transitive closure of `sb ∪ sw`. -/
inductive HB {E : Type} (ex : Exec E) : E → E → Prop where
  | sb    {a b : E} : ex.sb a b → HB ex a b
  | sw    {a b : E} : ex.sw a b → HB ex a b
  | trans {a b c : E} : HB ex a b → HB ex b c → HB ex a c

/-- Asymmetric Dekker (`xrcu_online` + `sigfence` vs. `gpsnap` + `smpmb`):
    either `smpmb()` lands at or before the pointer load `l`, or `storerel(rd->on, 1)` precedes `cut`. -/
theorem dekker_membarrier {w l cut : Nat} (hwl : w < l) :
    cut ≤ l ∨ w < cut := by
  cases Nat.lt_or_ge w cut with
  | inl h => exact Or.inr h
  | inr h => exact Or.inl (Nat.le_of_lt (Nat.lt_of_le_of_lt h hwl))

/-- Quiescent-state and offline reclamation happens-before chain. -/
theorem reclaim_hb {E : Type} (ex : Exec E)
    (access qsRel qsAcq cgpRel cgpAcq free : E)
    (h1 : ex.sb access qsRel)
    (h2 : ex.sw qsRel qsAcq)
    (h3 : ex.sb qsAcq cgpRel)
    (h4 : ex.sw cgpRel cgpAcq)
    (h5 : ex.sb cgpAcq free) :
    HB ex access free :=
  .trans (.sb h1) (.trans (.sw h2) (.trans (.sb h3) (.trans (.sw h4) (.sb h5))))

/-- Distributed hazard scanner happens-before chain (`hzbump` to `hzsnap` verification). -/
theorem hzsnap_dirty_hb {E : Type} (ex : Exec E)
    (bump unpinRel scanAcq checkAcq : E)
    (h1 : ex.sb bump unpinRel)
    (h2 : ex.sw unpinRel scanAcq)
    (h3 : ex.sb scanAcq checkAcq) :
    HB ex bump checkAcq :=
  .trans (.sb h1) (.trans (.sw h2) (.sb h3))

/-- Under write-read coherence, observing an unpin during scan forces `hzsnap` to see `cur ≠ snap`. -/
theorem hzsnap_sees_bump {E : Type} (ex : Exec E)
    (bump unpinRel scanAcq checkAcq : E) (snap cur : Nat)
    (h1 : ex.sb bump unpinRel)
    (h2 : ex.sw unpinRel scanAcq)
    (h3 : ex.sb scanAcq checkAcq)
    (coh : HB ex bump checkAcq → snap + 1 ≤ cur) :
    cur ≠ snap := by
  have hle : snap + 1 ≤ cur :=
    coh (hzsnap_dirty_hb ex bump unpinRel scanAcq checkAcq h1 h2 h3)
  intro heq
  rw [heq] at hle
  exact Nat.not_succ_le_self snap hle

/-- Distinct RMWs on `l->ev` (`wake` vs. `monsleep`) are totally ordered in modification order. -/
theorem wake_monsleep_mo {moW moM : Nat} (hne : moW ≠ moM) :
    moW < moM ∨ moM < moW := by
  cases Nat.lt_or_ge moW moM with
  | inl h => exact Or.inl h
  | inr h =>
    cases Nat.lt_or_eq_of_le h with
    | inl hlt => exact Or.inr hlt
    | inr heq => exact absurd heq.symm hne

/-- Slot reuse happens-before chain (`reapdead` to `slotclaim`). -/
theorem slot_reuse_hb {E : Type} (ex : Exec E)
    (flush clearReady clearUsedRel claimUsedAcq initRd : E)
    (h1 : ex.sb flush clearReady)
    (h2 : ex.sb clearReady clearUsedRel)
    (h3 : ex.sw clearUsedRel claimUsedAcq)
    (h4 : ex.sb claimUsedAcq initRd) :
    HB ex flush initRd :=
  .trans (.sb h1) (.trans (.sb h2) (.trans (.sw h3) (.sb h4)))

end Weak

/-! ## 4. Bloom Filter and Binary Search Soundness (`hzhash`, `hzhas`, `hzmark`) -/

namespace Filter

def bloomHas (hash : Nat → Nat) : List Nat → Nat → Bool
  | [],      _   => false
  | x :: xs, bit => if Nat.beq (hash x) bit then true else bloomHas hash xs bit

theorem nat_beq_refl : ∀ n : Nat, Nat.beq n n = true
  | 0     => rfl
  | n + 1 => nat_beq_refl n

/-- Bloom filter soundness: zero false negatives for any hash function. -/
theorem bloom_no_false_negatives (hash : Nat → Nat) :
    ∀ (pins : List Nat) (p : Nat), p ∈ pins → bloomHas hash pins (hash p) = true
  | [], _, h => nomatch h
  | x :: xs, p, h =>
    match h with
    | .head _ => by
      show (if Nat.beq (hash p) (hash p) = true then true else bloomHas hash xs (hash p)) = true
      rw [nat_beq_refl]; rfl
    | .tail _ hm =>
      let ih := bloom_no_false_negatives hash xs p hm
      show (if Nat.beq (hash x) (hash p) = true then true else bloomHas hash xs (hash p)) = true from
        match hb : Nat.beq (hash x) (hash p) with
        | true  => rfl
        | false => ih

/-- Non-decreasing list predicate matching `qsort(..., cmpuptr)`. -/
inductive Sorted : List Nat → Prop where
  | nil  : Sorted []
  | cons {x : Nat} {xs : List Nat} :
      (∀ y, y ∈ xs → x ≤ y) → Sorted xs → Sorted (x :: xs)

def splitAt : Nat → List Nat → List Nat × List Nat
  | 0,     xs      => ([], xs)
  | _,     []      => ([], [])
  | k + 1, x :: xs => (x :: (splitAt k xs).1, (splitAt k xs).2)

theorem splitAt_mem : ∀ (k : Nat) (xs : List Nat) (p : Nat),
    p ∈ xs → p ∈ (splitAt k xs).1 ∨ p ∈ (splitAt k xs).2
  | 0, _, _, h => Or.inr h
  | _ + 1, [], _, h => nomatch h
  | k + 1, x :: xs, p, h =>
    match h with
    | .head _ => Or.inl (.head _)
    | .tail _ hm =>
      match splitAt_mem k xs p hm with
      | .inl hl => Or.inl (.tail x hl)
      | .inr hr => Or.inr hr

theorem splitAt_mem_rev : ∀ (k : Nat) (xs : List Nat) (p : Nat),
    p ∈ (splitAt k xs).1 ∨ p ∈ (splitAt k xs).2 → p ∈ xs
  | 0, _, _, .inl hl => nomatch hl
  | 0, _, _, .inr hr => hr
  | _ + 1, [], _, .inl hl => nomatch hl
  | _ + 1, [], _, .inr hr => nomatch hr
  | k + 1, x :: xs, p, .inl hl =>
    match hl with
    | .head _ => .head _
    | .tail _ hm => .tail x (splitAt_mem_rev k xs p (.inl hm))
  | k + 1, x :: xs, p, .inr hr =>
    .tail x (splitAt_mem_rev k xs p (.inr hr))

theorem splitAt_sorted : ∀ (k : Nat) (xs : List Nat),
    Sorted xs →
    Sorted (splitAt k xs).1 ∧ Sorted (splitAt k xs).2 ∧
    (∀ a b, a ∈ (splitAt k xs).1 →
            b ∈ (splitAt k xs).2 → a ≤ b)
  | 0, _, hs =>
      ⟨.nil, hs, fun _ _ ha _ => nomatch ha⟩
  | _ + 1, [], _ =>
      ⟨.nil, .nil, fun _ _ ha _ => nomatch ha⟩
  | k + 1, x :: xs, .cons hle hxs =>
      let ih := splitAt_sorted k xs hxs
      ⟨.cons
          (fun y hy =>
            hle y (splitAt_mem_rev k xs y (Or.inl hy)))
        ih.1,
       ih.2.1,
       fun a b ha hb =>
         match ha with
         | .head _ =>
             hle b (splitAt_mem_rev k xs b (Or.inr hb))
         | .tail _ ha' =>
             ih.2.2 a b ha' hb⟩

def half : Nat → Nat
  | 0     => 0
  | 1     => 0
  | n + 2 => half n + 1

theorem half_pos : ∀ n, 2 ≤ n → 1 ≤ half n
  | 0, h => nomatch h
  | 1, h => nomatch Nat.le_of_succ_le_succ h
  | n + 2, _ => Nat.succ_le_succ (Nat.zero_le (half n))

theorem half_lt : ∀ n, 1 ≤ n → half n < n
  | 0, h => nomatch h
  | 1, _ => Nat.zero_lt_succ 0
  | 2, _ => Nat.lt_succ_self 1
  | m + 3, _ =>
    Nat.lt_succ_of_lt (Nat.succ_lt_succ (half_lt (m + 1) (Nat.succ_le_succ (Nat.zero_le m))))

/-- Fuel-bounded binary search matching `hzhas()`. -/
def bsearch : Nat → List Nat → Nat → Bool
  | _,     [],          _   => false
  | _,     [x],         key => Nat.beq x key
  | 0,     _ :: _ :: _, _   => false
  | f + 1, x :: y :: r, key =>
    let xs := x :: y :: r
    match (splitAt (half xs.length) xs).2 with
    | []     => false
    | m :: _ =>
      if m ≤ key then bsearch f (splitAt (half xs.length) xs).2 key
      else bsearch f (splitAt (half xs.length) xs).1 key

theorem splitAt_len : ∀ (k : Nat) (xs : List Nat),
    (splitAt k xs).1.length + (splitAt k xs).2.length = xs.length
  | 0,     xs      => Nat.zero_add _
  | _ + 1, []      => rfl
  | k + 1, _ :: xs => by
    show ((splitAt k xs).1.length + 1) + (splitAt k xs).2.length = xs.length + 1
    rw [Nat.add_right_comm, splitAt_len k xs]

theorem splitAt_fst_len : ∀ (k : Nat) (xs : List Nat),
    k ≤ xs.length → (splitAt k xs).1.length = k
  | 0,     _,       _  => rfl
  | _ + 1, [],      h  => nomatch h
  | k + 1, _ :: xs, h  => by
    show (splitAt k xs).1.length + 1 = k + 1
    rw [splitAt_fst_len k xs (Nat.le_of_succ_le_succ h)]

/-- Binary search soundness: if `xs` is sorted and `key ∈ xs`, `bsearch` returns `true`. -/
theorem bsearch_sound : ∀ (fuel : Nat) (xs : List Nat) (key : Nat),
    xs.length ≤ fuel → Sorted xs → key ∈ xs → bsearch fuel xs key = true
  | _, [], _, _, _, h => nomatch h
  | f, [x], key, _, _, h =>
    match h with
    | .head _ => by
      cases f <;> exact nat_beq_refl key
    | .tail _ h' => nomatch h'
  | 0, _ :: _ :: _, _, hlen, _, _ => nomatch hlen
  | f + 1, x :: y :: rest, key, hlen, hsort, hmem => by
    let xs := x :: y :: rest
    have h2 : 2 ≤ xs.length := Nat.succ_le_succ (Nat.succ_le_succ (Nat.zero_le _))
    have hhalf_pos : 1 ≤ half xs.length := half_pos xs.length h2
    have hhalf_lt : half xs.length < xs.length :=
      half_lt xs.length (Nat.le_trans (Nat.le_succ 1) h2)
    have hlo_len : (splitAt (half xs.length) xs).1.length = half xs.length :=
      splitAt_fst_len (half xs.length) xs (Nat.le_of_lt hhalf_lt)
    have hsum := splitAt_len (half xs.length) xs
    have hlo_lt : (splitAt (half xs.length) xs).1.length < xs.length := by rw [hlo_len]; exact hhalf_lt
    have hhi_lt : (splitAt (half xs.length) xs).2.length < xs.length := by
      rw [hlo_len] at hsum
      exact Nat.lt_of_lt_of_le (Nat.lt_of_le_of_lt (Nat.le_refl _) (Nat.lt_add_of_pos_left hhalf_pos))
        (by rw [hsum]; exact Nat.le_refl _)
    have hlo_f : (splitAt (half xs.length) xs).1.length ≤ f :=
      Nat.le_of_succ_le_succ (Nat.le_trans hlo_lt hlen)
    have hhi_f : (splitAt (half xs.length) xs).2.length ≤ f :=
      Nat.le_of_succ_le_succ (Nat.le_trans hhi_lt hlen)
    have hsp := splitAt_sorted (half xs.length) xs hsort
    have hlo_s := hsp.1
    have hhi_s := hsp.2.1
    have hlr := hsp.2.2
    show (match (splitAt (half xs.length) xs).2 with
          | [] => false
          | m :: _ => if m ≤ key then bsearch f (splitAt (half xs.length) xs).2 key
                      else bsearch f (splitAt (half xs.length) xs).1 key) = true
    cases hhi : (splitAt (half xs.length) xs).2 with
    | nil =>
      rw [hhi, hlo_len] at hsum
      exact absurd hsum (Nat.ne_of_lt hhalf_lt)
    | cons m ms =>
      rw [hhi] at hhi_f hhi_s hlr
      dsimp
      by_cases hmk : m ≤ key
      · rw [ifT hmk]
        have hmem_hi : key ∈ m :: ms := by
          cases splitAt_mem (half xs.length) xs key hmem with
          | inr hr => rw [hhi] at hr; exact hr
          | inl hl =>
            have hkm : key ≤ m := hlr key m hl (.head _)
            have heq : key = m := Nat.le_antisymm hkm hmk
            rw [heq]; exact .head _
        exact bsearch_sound f (m :: ms) key hhi_f hhi_s hmem_hi
      · rw [ifF hmk]
        have hmem_lo : key ∈ (splitAt (half xs.length) xs).1 := by
          cases splitAt_mem (half xs.length) xs key hmem with
          | inl hl => exact hl
          | inr hr =>
            rw [hhi] at hr
            cases hr with
            | head _ => exact absurd (Nat.le_refl key) hmk
            | tail _ hms =>
              cases hhi_s with
              | cons hmle _ => exact absurd (hmle key hms) hmk
        exact bsearch_sound f (splitAt (half xs.length) xs).1 key hlo_f hlo_s hmem_lo

/-- Combined `hzmark` soundness: any pinned pointer in a sorted snapshot passes both checks. -/
theorem hzmark_sound (hash : Nat → Nat) (pins : List Nat) (p : Nat)
    (hs : Sorted pins) (hm : p ∈ pins) :
    bloomHas hash pins (hash p) = true ∧ bsearch pins.length pins p = true :=
  ⟨bloom_no_false_negatives hash pins p hm, bsearch_sound pins.length pins p (Nat.le_refl _) hs hm⟩

end Filter

/-! ## 5. Slab Queues and Callback Accounting (`slabqpush`, `slabqpop`, `slabrun`) -/

namespace Slab

/-- Retired slab entry `(ptr, isBulk)`. -/
abbrev Entry := Nat × Bool

/-- Partitions slab entries into `(kept, invoked)` according to `keep`. -/
def slabrun (keep : Nat → Bool) : List Entry → List Entry × List Entry
  | []      => ([], [])
  | e :: es =>
    if keep e.1 then (e :: (slabrun keep es).1, (slabrun keep es).2)
    else ((slabrun keep es).1, e :: (slabrun keep es).2)

/-- Every entry is either kept (`keep = true`) or invoked (`keep = false`), preserving total count. -/
theorem slabrun_partition (keep : Nat → Bool) :
    ∀ (es : List Entry),
      (∀ e, e ∈ (slabrun keep es).1 → keep e.1 = true) ∧
      (∀ e, e ∈ (slabrun keep es).2 → keep e.1 = false) ∧
      (slabrun keep es).1.length + (slabrun keep es).2.length = es.length
  | [] => ⟨fun _ h => (nomatch h), fun _ h => (nomatch h), rfl⟩
  | e :: es => by
    have ih := slabrun_partition keep es
    have hk := ih.1
    have hr := ih.2.1
    have hlen := ih.2.2
    cases hke : keep e.1 with
    | true =>
      have hsr : slabrun keep (e :: es) = (e :: (slabrun keep es).1, (slabrun keep es).2) := by
        show (if keep e.1 = true then _ else _) = _
        rw [hke]; rfl
      rw [hsr]
      refine ⟨fun x hx => ?_, hr, ?_⟩
      · cases hx with
        | head => exact hke
        | tail _ hm => exact hk x hm
      · show ((slabrun keep es).1.length + 1) + (slabrun keep es).2.length = es.length + 1
        rw [Nat.add_right_comm, hlen]
    | false =>
      have hsr : slabrun keep (e :: es) = ((slabrun keep es).1, e :: (slabrun keep es).2) := by
        show (if keep e.1 = true then _ else _) = _
        rw [hke]; rfl
      rw [hsr]
      refine ⟨hk, fun x hx => ?_, ?_⟩
      · cases hx with
        | head => exact hke
        | tail _ hm => exact hr x hm
      · show (slabrun keep es).1.length + ((slabrun keep es).2.length + 1) = es.length + 1
        rw [← Nat.add_assoc, hlen]

end Slab

#print axioms Quorum.reclaim_safe
#print axioms Quorum.no_lost_wakeup
#print axioms Quorum.reclaim_reachable
#print axioms Hazard.checked_scan_safe
#print axioms Hazard.pinned_is_seen
#print axioms Hazard.downward_move_missed
#print axioms Weak.off_is_late
#print axioms Weak.moved_is_late
#print axioms Weak.hazard_is_seen
#print axioms Weak.dekker_membarrier
#print axioms Weak.reclaim_hb
#print axioms Weak.hzsnap_dirty_hb
#print axioms Weak.hzsnap_sees_bump
#print axioms Weak.wake_monsleep_mo
#print axioms Weak.slot_reuse_hb
#print axioms Filter.bloom_no_false_negatives
#print axioms Filter.bsearch_sound
#print axioms Filter.hzmark_sound
#print axioms Slab.slabrun_partition

end Xrcu
