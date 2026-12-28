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
- `Xrcu.Slot`   : Slot reclamation invariants and safety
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

/-- Progress (liveness): any untimed blocked monitor that is still pending
    can transition to `.run` in at most two wakeup-delivery steps. -/
theorem blocked_monitor_wakes {home : Fin r → Fin n} (hn : 1 ≤ n) {s : State n r}
    (hr : Reachable home s) (k : Fin n) (hb : s.ph k = .blocked)
    (ht : s.timed k = false) (hp : pending s k = true) :
    ∃ s', Reachable home s' ∧ s'.ph k = .run := by
  have inv := invariants hn hr
  have hnot_run : s.ph k ≠ .run := fun e => Phase.noConfusion (hb.symm.trans e)
  have hnot_arm : s.ph k ≠ .armed := fun e => Phase.noConfusion (hb.symm.trans e)
  cases no_lost_wakeup hn hr k hb ht hp with
  | inr hsig =>
    refine ⟨_, hr.step (.deliver s k hsig hnot_arm), upd_eq _ _ _⟩
  | inl hex =>
    obtain ⟨m, htw⟩ := hex
    have hr1 := hr.step (.wake s m k htw)
    have hsig1 : (upd s.signal k (s.signal k || s.evSleep k)) k = true :=
      (upd_eq _ _ _).trans (or_true_of (inv.2.1.armed k hnot_run))
    refine ⟨_, hr1.step (.deliver _ k hsig1 hnot_arm), upd_eq _ _ _⟩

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

/-- State for the distributed checked scanner with per-reader generation counters (`rd->hzgen`),
    reader `ready` bits (`g->ready`), dynamic slot count (`segappend`),
    concurrent per-slot announcements (`armed`), and concrete gathered pointers (`hzbuf`). -/
structure CState where
  n         : Nat
  snapN     : Nat
  slot      : Nat → Option Nat
  pos       : Nat
  gathered  : List Nat
  gen       : Nat → Nat   -- indexed by reader id (`owner i`)
  snap      : Nat → Nat   -- snapshot of each reader's `hzgen`
  ready     : Nat → Bool  -- indexed by reader id (`g->ready`)
  snapReady : Nat → Bool  -- snapshot of `g->ready` at `restart`
  armed     : Nat → Bool  -- concurrent in-flight announcements per slot

inductive CStep (owner : Nat → Nat) (p : Nat) : CState → CState → Prop where
  | restart (s : CState) :
      CStep owner p s { s with
        pos := 0, gathered := [], snap := s.gen, snapReady := s.ready, snapN := s.n }
  | scan (s : CState) (h : s.pos < s.snapN) :
      CStep owner p s { s with
        pos      := s.pos + 1
        gathered := match s.slot s.pos with
                    | some v => v :: s.gathered
                    | none   => s.gathered }
  | grow (s : CState) (dn : Nat) :
      CStep owner p s { s with n := s.n + dn }
  | regReady (s : CState) (r : Nat) :
      CStep owner p s { s with
        ready := upd s.ready r true
        gen   := upd s.gen r (s.gen r + 1) }
  | copy (s : CState) (i j : Nat)
      (hi : s.slot i = some p) (hj : j < s.n)
      (hr : s.ready (owner j) = true) (hna : s.armed j = false) :
      CStep owner p s { s with slot := upd s.slot j (some p) }
  | announce (s : CState) (i : Nat) (bump : Bool) (hin : i < s.n)
      (still : ∃ k, k ≠ i ∧ k < s.n ∧ s.slot k = some p ∧
        s.ready (owner k) = true ∧ s.armed k = false)
      (quiet : bump = false →
        ∃ k, i < k ∧ k < s.snapN ∧ s.slot k = some p ∧
          s.ready (owner k) = true ∧ s.snapReady (owner k) = true ∧ s.armed k = false) :
      CStep owner p s { s with
        armed := upd s.armed i true
        gen   := if bump then upd s.gen (owner i) (s.gen (owner i) + 1) else s.gen }
  | remove (s : CState) (i : Nat) (h : s.armed i = true) :
      CStep owner p s { s with
        slot  := upd s.slot i none
        armed := upd s.armed i false }
  | clearAfterBump (s : CState) (i : Nat)
      (hbumped : s.snap (owner i) < s.gen (owner i))
      (still : ∃ k, k ≠ i ∧ k < s.n ∧ s.slot k = some p ∧
        s.ready (owner k) = true ∧ s.armed k = false) :
      CStep owner p s { s with slot := upd s.slot i none }
  | reap (s : CState) (r : Nat)
      (still : ∃ k, owner k ≠ r ∧ k < s.n ∧ s.slot k = some p ∧
        s.ready (owner k) = true ∧ s.armed k = false) :
      CStep owner p s { s with
        ready := upd s.ready r false
        slot  := fun k => if owner k = r then none else s.slot k }

inductive CReach (owner : Nat → Nat) (p : Nat) (s0 : CState) : CState → Prop where
  | refl : CReach owner p s0 s0
  | step {s s'} : CReach owner p s0 s → CStep owner p s s' → CReach owner p s0 s'

structure CInv (owner : Nat → Nat) (p : Nat) (s : CState) : Prop where
  nle  : s.snapN ≤ s.n
  mono : ∀ r, s.snap r ≤ s.gen r
  held : ∃ k, k < s.n ∧ s.slot k = some p ∧ s.ready (owner k) = true ∧ s.armed k = false
  scan : (∀ k, k < s.snapN → s.gen (owner k) = s.snap (owner k)) →
         (∀ k, k < s.snapN → s.snapReady (owner k) = true → s.ready (owner k) = true) →
         p ∈ s.gathered ∨
           ∃ k, s.pos ≤ k ∧ k < s.snapN ∧ s.slot k = some p ∧
             s.ready (owner k) = true ∧ s.snapReady (owner k) = true ∧ s.armed k = false

theorem cinv_step {owner : Nat → Nat} {p : Nat} {s s' : CState}
    (h : CInv owner p s) (st : CStep owner p s s') : CInv owner p s' := by
  cases st with
  | restart =>
    refine ⟨Nat.le_refl _, fun _ => Nat.le_refl _, h.held, fun _ _ => Or.inr ?_⟩
    obtain ⟨k, hkn, hs, hr, ha⟩ := h.held
    exact ⟨k, Nat.zero_le k, hkn, hs, hr, hr, ha⟩
  | scan hp =>
    refine ⟨h.nle, h.mono, h.held, fun hd hrm => ?_⟩
    cases h.scan hd hrm with
    | inl hm =>
      refine Or.inl ?_
      show p ∈ (match s.slot s.pos with | some v => v :: s.gathered | none => s.gathered)
      cases s.slot s.pos with
      | none => exact hm
      | some v => exact .tail v hm
    | inr b =>
      obtain ⟨k, hle, hkn, hs, hr, hsr, ha⟩ := b
      cases Nat.lt_or_eq_of_le hle with
      | inl lt => exact Or.inr ⟨k, lt, hkn, hs, hr, hsr, ha⟩
      | inr e =>
        refine Or.inl ?_
        show p ∈ (match s.slot s.pos with | some v => v :: s.gathered | none => s.gathered)
        rw [e, hs]
        exact .head _
  | grow dn =>
    refine ⟨Nat.le_trans h.nle (Nat.le_add_right _ _), h.mono, ?_, h.scan⟩
    obtain ⟨k, hkn, hs, hr, ha⟩ := h.held
    exact ⟨k, Nat.lt_of_lt_of_le hkn (Nat.le_add_right _ _), hs, hr, ha⟩
  | regReady r0 =>
    refine ⟨h.nle, ?_, ?_, fun hd hrm' => ?_⟩
    · intro r
      show s.snap r ≤ upd s.gen r0 (s.gen r0 + 1) r
      cases Nat.decEq r r0 with
      | isTrue e => rw [e, upd_eq]; exact Nat.le_succ_of_le (h.mono r0)
      | isFalse ne => rw [upd_ne _ _ ne]; exact h.mono r
    · obtain ⟨k, hkn, hs, hr, ha⟩ := h.held
      refine ⟨k, hkn, hs, ?_, ha⟩
      show upd s.ready r0 true (owner k) = true
      cases Nat.decEq (owner k) r0 with
      | isTrue e => rw [e, upd_eq]
      | isFalse ne => rw [upd_ne _ _ ne]; exact hr
    · have hne_all : ∀ k, k < s.snapN → owner k ≠ r0 := by
        intro k hk e
        have h1 : upd s.gen r0 (s.gen r0 + 1) (owner k) = s.snap (owner k) := hd k hk
        rw [e, upd_eq] at h1
        exact absurd (h1 ▸ h.mono r0) (Nat.not_succ_le_self _)
      have hgd : ∀ k, k < s.snapN → s.gen (owner k) = s.snap (owner k) := by
        intro k hk
        have h1 : upd s.gen r0 (s.gen r0 + 1) (owner k) = s.snap (owner k) := hd k hk
        rw [upd_ne _ _ (hne_all k hk)] at h1; exact h1
      have hrm : ∀ k, k < s.snapN → s.snapReady (owner k) = true → s.ready (owner k) = true := by
        intro k hk hsr
        have h1 : upd s.ready r0 true (owner k) = true := hrm' k hk hsr
        rw [upd_ne _ _ (hne_all k hk)] at h1; exact h1
      cases h.scan hgd hrm with
      | inl a => exact Or.inl a
      | inr b =>
        obtain ⟨w, hle, hwn, hs, hr, hsr, ha⟩ := b
        exact Or.inr ⟨w, hle, hwn, hs, (upd_ne _ _ (hne_all w hwn)).trans hr, hsr, ha⟩
  | copy i j hi hj hrj hna =>
    have keep : ∀ k, s.slot k = some p → upd s.slot j (some p) k = some p := by
      intro k hk
      cases Nat.decEq k j with
      | isTrue e => subst e; exact upd_eq _ _ _
      | isFalse ne => rw [upd_ne _ _ ne]; exact hk
    refine ⟨h.nle, h.mono, ⟨j, hj, upd_eq _ _ _, hrj, hna⟩, fun hd hrm => ?_⟩
    cases h.scan hd hrm with
    | inl a => exact Or.inl a
    | inr b =>
      obtain ⟨k, hle, hkn, hs, hr, hsr, ha⟩ := b
      exact Or.inr ⟨k, hle, hkn, keep k hs, hr, hsr, ha⟩
  | announce i bump hin still quiet =>
    refine ⟨h.nle, ?_, ?_, fun hd hrm => ?_⟩
    · intro r
      cases bump with
      | false => exact h.mono r
      | true =>
        show s.snap r ≤ upd s.gen (owner i) (s.gen (owner i) + 1) r
        cases Nat.decEq r (owner i) with
        | isTrue e => subst e; rw [upd_eq]; exact Nat.le_succ_of_le (h.mono (owner i))
        | isFalse ne => rw [upd_ne _ _ ne]; exact h.mono r
    · obtain ⟨k, ne, hkn, hs, hr, ha⟩ := still
      exact ⟨k, hkn, hs, hr, (upd_ne _ _ ne).trans ha⟩
    · cases bump with
      | true =>
        have hgd : ∀ k, k < s.snapN → s.gen (owner k) = s.snap (owner k) := by
          intro k hk
          have h1 : upd s.gen (owner i) (s.gen (owner i) + 1) (owner k) = s.snap (owner k) :=
            hd k hk
          cases Nat.decEq (owner k) (owner i) with
          | isTrue e =>
            rw [e, upd_eq] at h1
            exact absurd (h1 ▸ h.mono (owner i)) (Nat.not_succ_le_self _)
          | isFalse ne =>
            rw [upd_ne _ _ ne] at h1; exact h1
        cases h.scan hgd hrm with
        | inl a => exact Or.inl a
        | inr b =>
          obtain ⟨w, hle, hwn, hs, hr, hsr, ha⟩ := b
          cases Nat.decEq w i with
          | isFalse ne => exact Or.inr ⟨w, hle, hwn, hs, hr, hsr, (upd_ne _ _ ne).trans ha⟩
          | isTrue e =>
            have h1 : upd s.gen (owner i) (s.gen (owner i) + 1) (owner w) = s.snap (owner w) :=
              hd w hwn
            rw [e, upd_eq] at h1
            exact absurd (h1 ▸ h.mono (owner i)) (Nat.not_succ_le_self _)
      | false =>
        cases h.scan hd hrm with
        | inl a => exact Or.inl a
        | inr b =>
          obtain ⟨w, hle, hwn, hs, hr, hsr, ha⟩ := b
          refine Or.inr ?_
          cases Nat.decEq w i with
          | isFalse ne => exact ⟨w, hle, hwn, hs, hr, hsr, (upd_ne _ _ ne).trans ha⟩
          | isTrue e =>
            obtain ⟨k, gt, hkn, hk, hrk, hsrk, hak⟩ := quiet rfl
            exact ⟨k, Nat.le_of_lt (Nat.lt_of_le_of_lt (e ▸ hle) gt), hkn, hk, hrk, hsrk,
              (upd_ne _ _ (Nat.ne_of_gt gt)).trans hak⟩
  | remove i ha =>
    have keep : ∀ k, s.slot k = some p → s.armed k = false →
        upd s.slot i none k = some p := by
      intro k hk hna
      have ki : k ≠ i := fun e => Bool.noConfusion (hna.symm.trans (e ▸ ha))
      rw [upd_ne _ _ ki]; exact hk
    have keepA : ∀ k, s.armed k = false → upd s.armed i false k = false := by
      intro k hna
      cases Nat.decEq k i with
      | isTrue e => subst e; exact upd_eq _ _ _
      | isFalse ne => rw [upd_ne _ _ ne]; exact hna
    refine ⟨h.nle, h.mono, ?_, fun hd hrm => ?_⟩
    · obtain ⟨k, hkn, hs, hr, hna⟩ := h.held
      exact ⟨k, hkn, keep k hs hna, hr, keepA k hna⟩
    · cases h.scan hd hrm with
      | inl a => exact Or.inl a
      | inr b =>
        obtain ⟨k, hle, hkn, hs, hr, hsr, hna⟩ := b
        exact Or.inr ⟨k, hle, hkn, keep k hs hna, hr, hsr, keepA k hna⟩
  | clearAfterBump i hbumped still =>
    refine ⟨h.nle, h.mono, ?_, fun hd hrm => ?_⟩
    · obtain ⟨k, ne, hkn, hs, hr, ha⟩ := still
      exact ⟨k, hkn, (upd_ne _ _ ne).trans hs, hr, ha⟩
    · cases h.scan hd hrm with
      | inl a => exact Or.inl a
      | inr b =>
        obtain ⟨w, hle, hwn, hs, hr, hsr, ha⟩ := b
        cases Nat.decEq w i with
        | isFalse ne => exact Or.inr ⟨w, hle, hwn, (upd_ne _ _ ne).trans hs, hr, hsr, ha⟩
        | isTrue e =>
          have h1 := hd w hwn
          rw [e] at h1
          exact absurd (h1 ▸ hbumped) (Nat.lt_irrefl _)
  | reap r0 still =>
    refine ⟨h.nle, h.mono, ?_, fun hd hrm' => ?_⟩
    · obtain ⟨k, hne, hkn, hs, hr, ha⟩ := still
      exact ⟨k, hkn, (ifF hne).trans hs, (upd_ne _ _ hne).trans hr, ha⟩
    · have hrm : ∀ k, k < s.snapN → s.snapReady (owner k) = true → s.ready (owner k) = true := by
        intro k hk hsr
        have h1 : upd s.ready r0 false (owner k) = true := hrm' k hk hsr
        cases Nat.decEq (owner k) r0 with
        | isTrue e => rw [e, upd_eq] at h1; exact Bool.noConfusion h1
        | isFalse ne => rw [upd_ne _ _ ne] at h1; exact h1
      cases h.scan hd hrm with
      | inl a => exact Or.inl a
      | inr b =>
        obtain ⟨w, hle, hwn, hs, hr, hsr, ha⟩ := b
        have h1 : upd s.ready r0 false (owner w) = true := hrm' w hwn hsr
        have hne : owner w ≠ r0 := fun e => by
          rw [e, upd_eq] at h1; exact Bool.noConfusion h1
        exact Or.inr ⟨w, hle, hwn, (ifF hne).trans hs, h1, hsr, ha⟩

theorem creach_inv {owner : Nat → Nat} {p : Nat} {s0 s : CState}
    (start : s0.pos = 0)
    (hnle : s0.snapN = s0.n)
    (hmono : ∀ r, s0.snap r ≤ s0.gen r)
    (pinned : ∃ k, k < s0.n ∧ s0.slot k = some p ∧
      s0.ready (owner k) = true ∧ s0.snapReady (owner k) = true ∧ s0.armed k = false)
    (r : CReach owner p s0 s) :
    CInv owner p s := by
  induction r with
  | refl =>
    obtain ⟨k, hkn, hs, hr, hsr, ha⟩ := pinned
    exact ⟨Nat.le_of_eq hnle, hmono, ⟨k, hkn, hs, hr, ha⟩,
      fun _ _ => Or.inr ⟨k, start ▸ Nat.zero_le k, hnle ▸ hkn, hs, hr, hsr, ha⟩⟩
  | step _ st ih => exact cinv_step ih st

/-- A completed clean scan must have gathered every continuously protected pointer `p`. -/
theorem checked_scan_safe {owner : Nat → Nat} {p : Nat} {s0 s : CState}
    (start : s0.pos = 0)
    (hnle : s0.snapN = s0.n)
    (hmono : ∀ r, s0.snap r ≤ s0.gen r)
    (pinned : ∃ k, k < s0.n ∧ s0.slot k = some p ∧
      s0.ready (owner k) = true ∧ s0.snapReady (owner k) = true ∧ s0.armed k = false)
    (r : CReach owner p s0 s) (done : s.pos = s.snapN)
    (cleanGen : ∀ k, k < s.snapN → s.gen (owner k) = s.snap (owner k))
    (cleanReady : ∀ k, k < s.snapN → s.snapReady (owner k) = true → s.ready (owner k) = true) :
    p ∈ s.gathered := by
  cases (creach_inv start hnle hmono pinned r).scan cleanGen cleanReady with
  | inl a => exact a
  | inr b =>
    obtain ⟨k, hle, hkn, _⟩ := b
    rw [done] at hle
    exact absurd hkn (Nat.not_lt_of_le hle)
end Hazard

/-! ## 3. RC11 Weak-Memory Model and Ordering Proofs -/

namespace Weak

/-- C11/RC11 memory ordering modes. -/
inductive Mode where
  | rlx | acq | rel | acq_rel | sc

def Mode.isAcq : Mode → Bool
  | .rlx     => false
  | .acq     => true
  | .rel     => false
  | .acq_rel => true
  | .sc      => true

def Mode.isRel : Mode → Bool
  | .rlx     => false
  | .acq     => false
  | .rel     => true
  | .acq_rel => true
  | .sc      => true

/-- Event kinds, including asymmetric `sigfence` (`atomic_signal_fence`) and OS `membarrier`. -/
inductive Kind where
  | read | write | rmw | fence | sigfence | membarrier

/-- Axiomatic RC11 execution graph over abstract events, locations, and values. -/
structure RC11Exec (E Loc Val : Type) where
  kind : E → Kind
  mode : E → Mode
  loc  : E → Option Loc
  val  : E → Option Val
  sb   : E → E → Prop   -- sequenced-before
  rf   : E → E → Prop   -- reads-from
  mo   : E → E → Prop   -- modification-order (per location)
  mb   : E → E → Prop   -- OS membarrier ordering between `membarrier` and `sigfence`

variable {E Loc Val : Type}

def isWrite (ex : RC11Exec E Loc Val) (e : E) : Prop :=
  ex.kind e = .write ∨ ex.kind e = .rmw

/-- Reads-before (`rb` / `fr`): read `r` reads from a write `mo`-before `w`. -/
def rb (ex : RC11Exec E Loc Val) (r w : E) : Prop :=
  ∃ w0, ex.rf w0 r ∧ ex.mo w0 w

/-- Synchronizes-with (`sw`): release-acquire `rf` or OS `membarrier`/`sigfence` edge. -/
inductive SW (ex : RC11Exec E Loc Val) : E → E → Prop where
  | relAcq {w r : E} :
      ex.rf w r → (ex.mode w).isRel = true → (ex.mode r).isAcq = true → SW ex w r
  | mb {a b : E} :
      ex.mb a b → SW ex a b

/-- Happens-before (`hb`): transitive closure of `sb ∪ sw`. -/
inductive HB (ex : RC11Exec E Loc Val) : E → E → Prop where
  | sb    {a b : E} : ex.sb a b → HB ex a b
  | sw    {a b : E} : SW ex a b → HB ex a b
  | trans {a b c : E} : HB ex a b → HB ex b c → HB ex a c

/-- Extended coherence order (`eco`): transitive closure of `rf ∪ mo ∪ rb`. -/
inductive Eco (ex : RC11Exec E Loc Val) : E → E → Prop where
  | rf    {a b : E} : ex.rf a b → Eco ex a b
  | mo    {a b : E} : ex.mo a b → Eco ex a b
  | rb    {a b : E} : rb ex a b → Eco ex a b
  | trans {a b c : E} : Eco ex a b → Eco ex b c → Eco ex a c

/-- `(sb ∪ rf)+` for RC11 no-thin-air acyclicity. -/
inductive SbRf (ex : RC11Exec E Loc Val) : E → E → Prop where
  | sb    {a b : E} : ex.sb a b → SbRf ex a b
  | rf    {a b : E} : ex.rf a b → SbRf ex a b
  | trans {a b c : E} : SbRf ex a b → SbRf ex b c → SbRf ex a c

/-- RC11 consistency axioms plus the OS `membarrier` total-order axiom. -/
structure Consistent (ex : RC11Exec E Loc Val) : Prop where
  coh         : ∀ a b, HB ex a b → ¬ Eco ex b a
  mo_irrefl   : ∀ w, ¬ ex.mo w w
  mo_trans    : ∀ a b c, ex.mo a b → ex.mo b c → ex.mo a c
  mo_total    : ∀ w1 w2 l, isWrite ex w1 → isWrite ex w2 →
                  ex.loc w1 = some l → ex.loc w2 = some l →
                  w1 ≠ w2 → ex.mo w1 w2 ∨ ex.mo w2 w1
  rf_func     : ∀ w1 w2 r, ex.rf w1 r → ex.rf w2 r → w1 = w2
  atomicity   : ∀ r w, ex.kind w = .rmw → ex.rf r w →
                  ¬ (∃ m, ex.mo r m ∧ ex.mo m w)
  no_thin_air : ∀ a, ¬ SbRf ex a a
  mb_total    : ∀ m f, ex.kind m = .membarrier → ex.kind f = .sigfence →
                  ex.mb m f ∨ ex.mb f m

/-- Asymmetric Dekker (`xrcu_online` + `sigfence` vs. `gpsnap` + `smpmb`):
    every `membarrier` is totally ordered with every `sigfence` on a registered thread. -/
theorem dekker_membarrier (ex : RC11Exec E Loc Val) (c : Consistent ex)
    {m f : E} (hm : ex.kind m = .membarrier) (hf : ex.kind f = .sigfence) :
    HB ex m f ∨ HB ex f m := by
  cases c.mb_total m f hm hf with
  | inl h => exact Or.inl (.sw (.mb h))
  | inr h => exact Or.inr (.sw (.mb h))

/-- If `gpsnap`/`gppoll` (after `smpmb()`) reads `on == 0` from store `p`,
    then `p` is `mo`-after the reader's `on = 1` store `w`. -/
theorem off_is_late (ex : RC11Exec E Loc Val) (c : Consistent ex)
    {l : Loc} {w f m rOn p : E}
    (hw_wr : isWrite ex w) (hp_wr : isWrite ex p)
    (hw_loc : ex.loc w = some l) (hp_loc : ex.loc p = some l)
    (hne : p ≠ w)
    (hwf : ex.sb w f) (hfm : ex.mb f m) (hmr : ex.sb m rOn)
    (hrf : ex.rf p rOn) :
    ex.mo w p := by
  have hhb : HB ex w rOn :=
    .trans (.sb hwf) (.trans (.sw (.mb hfm)) (.sb hmr))
  cases c.mo_total p w l hp_wr hw_wr hp_loc hw_loc hne with
  | inr hwp => exact hwp
  | inl hpw =>
    exact (c.coh w rOn hhb (.rb ⟨p, hrf, hpw⟩)).elim

/-- If `gpsnap` (after `smpmb()`) reads `qs` from `s` and a later `gppoll` reads a distinct `p`,
    then `p` cannot have happened before the reader's `sigfence` `f`. -/
theorem moved_is_late (ex : RC11Exec E Loc Val) (c : Consistent ex)
    {l : Loc} {f m rSnap rPoll s p : E}
    (hs_wr : isWrite ex s) (hp_wr : isWrite ex p)
    (hs_loc : ex.loc s = some l) (hp_loc : ex.loc p = some l)
    (hfm : ex.mb f m) (hms : ex.sb m rSnap) (hsp : ex.sb rSnap rPoll)
    (hrf_s : ex.rf s rSnap) (hrf_p : ex.rf p rPoll)
    (hdiff : p ≠ s) :
    ¬ HB ex p f := by
  intro hpf
  have hpr : HB ex p rSnap :=
    .trans hpf (.trans (.sw (.mb hfm)) (.sb hms))
  cases c.mo_total s p l hs_wr hp_wr hs_loc hp_loc hdiff.symm with
  | inl hsp_mo =>
    exact c.coh p rSnap hpr (.rb ⟨s, hrf_s, hsp_mo⟩)
  | inr hps_mo =>
    have heco : Eco ex rPoll rSnap :=
      .trans (.rb ⟨p, hrf_p, hps_mo⟩) (.rf hrf_s)
    exact c.coh rSnap rPoll (.sb hsp) heco

theorem hazard_is_seen (ex : RC11Exec E Loc Val) (c : Consistent ex)
    {l : Loc} {pin f m rHz q : E}
    (hpin_wr : isWrite ex pin) (hq_wr : isWrite ex q)
    (hpin_loc : ex.loc pin = some l) (hq_loc : ex.loc q = some l)
    (hne : q ≠ pin)
    (hpf : ex.sb pin f) (hfm : ex.mb f m) (hmr : HB ex m rHz)
    (hrf : ex.rf q rHz) :
    ex.mo pin q := by
  have hhb : HB ex pin rHz :=
    .trans (.sb hpf) (.trans (.sw (.mb hfm)) hmr)
  cases c.mo_total q pin l hq_wr hpin_wr hq_loc hpin_loc hne with
  | inr hpq => exact hpq
  | inl hqp =>
    exact (c.coh pin rHz hhb (.rb ⟨q, hrf, hqp⟩)).elim

theorem reclaim_hb (ex : RC11Exec E Loc Val)
    {access qsRel qsAcq cgpRel cgpAcq free : E}
    (h1 : ex.sb access qsRel)
    (h2 : ex.rf qsRel qsAcq)
    (h2r : (ex.mode qsRel).isRel = true) (h2a : (ex.mode qsAcq).isAcq = true)
    (h3 : HB ex qsAcq cgpRel)
    (h4 : ex.rf cgpRel cgpAcq)
    (h4r : (ex.mode cgpRel).isRel = true) (h4a : (ex.mode cgpAcq).isAcq = true)
    (h5 : ex.sb cgpAcq free) :
    HB ex access free :=
  .trans (.sb h1) (.trans (.sw (.relAcq h2 h2r h2a))
    (.trans h3 (.trans (.sw (.relAcq h4 h4r h4a)) (.sb h5))))

/-- Distributed hazard scanner happens-before chain (`hzbump` to `hzsnap` verification). -/
theorem hzsnap_dirty_hb (ex : RC11Exec E Loc Val)
    {bump unpinRel scanAcq checkAcq : E}
    (h1 : ex.sb bump unpinRel)
    (h2 : ex.rf unpinRel scanAcq)
    (h2r : (ex.mode unpinRel).isRel = true) (h2a : (ex.mode scanAcq).isAcq = true)
    (h3 : ex.sb scanAcq checkAcq) :
    HB ex bump checkAcq :=
  .trans (.sb h1) (.trans (.sw (.relAcq h2 h2r h2a)) (.sb h3))

/-- Under RC11 coherence, observing an unpin during scan forces `hzsnap` to not read the stale `snap` write. -/
theorem hzsnap_sees_bump (ex : RC11Exec E Loc Val) (c : Consistent ex)
    {bump unpinRel scanAcq checkAcq snap cur : E}
    (h1 : ex.sb bump unpinRel)
    (h2 : ex.rf unpinRel scanAcq)
    (h2r : (ex.mode unpinRel).isRel = true) (h2a : (ex.mode scanAcq).isAcq = true)
    (h3 : ex.sb scanAcq checkAcq)
    (hmo : ex.mo snap bump)
    (hrf : ex.rf cur checkAcq) :
    cur ≠ snap := by
  intro heq
  subst heq
  have hhb := hzsnap_dirty_hb ex h1 h2 h2r h2a h3
  exact c.coh bump checkAcq hhb (.rb ⟨cur, hrf, hmo⟩)

/-- Distinct RMWs on `l->ev` (`wake` vs. `monsleep`) are totally ordered in modification order. -/
theorem wake_monsleep_mo (ex : RC11Exec E Loc Val) (c : Consistent ex)
    {l : Loc} {w m : E}
    (hw : ex.kind w = .rmw) (hm : ex.kind m = .rmw)
    (hw_loc : ex.loc w = some l) (hm_loc : ex.loc m = some l)
    (hne : w ≠ m) :
    ex.mo w m ∨ ex.mo m w :=
  c.mo_total w m l (Or.inr hw) (Or.inr hm) hw_loc hm_loc hne

/-- Slot reuse happens-before chain (`reapdead` to `slotclaim`) derived from release-acquire `rf`. -/
theorem slot_reuse_hb (ex : RC11Exec E Loc Val)
    {flush clearReady clearUsedRel claimUsedAcq initRd : E}
    (h1 : ex.sb flush clearReady)
    (h2 : ex.sb clearReady clearUsedRel)
    (h3 : ex.rf clearUsedRel claimUsedAcq)
    (h3r : (ex.mode clearUsedRel).isRel = true)
    (h3a : (ex.mode claimUsedAcq).isAcq = true)
    (h4 : ex.sb claimUsedAcq initRd) :
    HB ex flush initRd :=
  .trans (.sb h1) (.trans (.sb h2) (.trans (.sw (.relAcq h3 h3r h3a)) (.sb h4)))

inductive WEv where
  | wr | sf | mb | rd

def WEv.lt (a b : WEv) : Prop :=
  match a with
  | .wr => match b with | .wr => False | .sf => True  | .mb => True  | .rd => True
  | .sf => match b with | .wr => False | .sf => False | .mb => True  | .rd => True
  | .mb => match b with | .wr => False | .sf => False | .mb => False | .rd => True
  | .rd => match b with | .wr => False | .sf => False | .mb => False | .rd => False

private theorem WEv.lt_irrefl {a : WEv} (h : WEv.lt a a) : False := by
  cases a <;> exact h

private theorem WEv.lt_trans {a b c : WEv} (h1 : WEv.lt a b) (h2 : WEv.lt b c) :
    WEv.lt a c := by
  cases a <;> cases b <;> cases c <;> first | exact trivial | exact h1.elim | exact h2.elim

def witnessExec : RC11Exec WEv Unit Unit where
  kind := fun
    | .wr => .write
    | .sf => .sigfence
    | .mb => .membarrier
    | .rd => .read
  mode := fun
    | .wr => .rel
    | .sf => .acq_rel
    | .mb => .sc
    | .rd => .acq
  loc := fun
    | .wr => some ()
    | .sf => none
    | .mb => none
    | .rd => some ()
  val := fun
    | .wr => some ()
    | .sf => none
    | .mb => none
    | .rd => some ()
  sb := fun a b => (a = .wr ∧ b = .sf) ∨ (a = .mb ∧ b = .rd)
  rf := fun a b => a = .wr ∧ b = .rd
  mo := fun _ _ => False
  mb := fun a b => a = .sf ∧ b = .mb

private theorem witness_hb_lt {a b : WEv} (h : HB witnessExec a b) : WEv.lt a b := by
  induction h with
  | sb hs =>
    cases hs with
    | inl h => cases h.1; cases h.2; exact trivial
    | inr h => cases h.1; cases h.2; exact trivial
  | sw hs =>
    cases hs with
    | relAcq hrf _ _ => cases hrf.1; cases hrf.2; exact trivial
    | mb hmb => cases hmb.1; cases hmb.2; exact trivial
  | trans _ _ ih1 ih2 => exact WEv.lt_trans ih1 ih2

private theorem witness_sbrf_lt {a b : WEv} (h : SbRf witnessExec a b) : WEv.lt a b := by
  induction h with
  | sb hs =>
    cases hs with
    | inl h => cases h.1; cases h.2; exact trivial
    | inr h => cases h.1; cases h.2; exact trivial
  | rf hrf => cases hrf.1; cases hrf.2; exact trivial
  | trans _ _ ih1 ih2 => exact WEv.lt_trans ih1 ih2

private theorem witness_eco_lt {a b : WEv} (h : Eco witnessExec a b) : WEv.lt a b := by
  induction h with
  | rf hrf => cases hrf.1; cases hrf.2; exact trivial
  | mo hmo => exact hmo.elim
  | rb hrb => obtain ⟨_, _, hmo⟩ := hrb; exact hmo.elim
  | trans _ _ ih1 ih2 => exact WEv.lt_trans ih1 ih2

/-- Non-vacuity witness: `Consistent` is satisfiable with `write`, `sigfence`, `membarrier`, `read`. -/
theorem consistent_nonvacuous : ∃ ex : RC11Exec WEv Unit Unit, Consistent ex := by
  refine ⟨witnessExec, {
    coh := fun _ _ hhb heco =>
      WEv.lt_irrefl (WEv.lt_trans (witness_hb_lt hhb) (witness_eco_lt heco))
    mo_irrefl := fun _ h => h
    mo_trans := fun _ _ _ h _ => h.elim
    mo_total := fun w1 w2 _ hw1 hw2 _ _ hne => by
      have h1 : w1 = .wr := by
        cases w1 <;> cases hw1 with
        | inl h => first | rfl | exact Kind.noConfusion h
        | inr h => exact Kind.noConfusion h
      have h2 : w2 = .wr := by
        cases w2 <;> cases hw2 with
        | inl h => first | rfl | exact Kind.noConfusion h
        | inr h => exact Kind.noConfusion h
      exact absurd (h1.trans h2.symm) hne
    rf_func := fun _ _ _ h1 h2 => h1.1.trans h2.1.symm
    atomicity := fun _ _ _ _ ⟨_, hmo, _⟩ => hmo
    no_thin_air := fun _ h => WEv.lt_irrefl (witness_sbrf_lt h)
    mb_total := fun m f hm hf => by
      have hm' : m = .mb := by cases m <;> first | rfl | exact Kind.noConfusion hm
      have hf' : f = .sf := by cases f <;> first | rfl | exact Kind.noConfusion hf
      exact Or.inr ⟨hf', hm'⟩
  }⟩

theorem rc11_no_use_after_free (ex : RC11Exec E Loc Val) (c : Consistent ex)
    {access qsRel qsAcq cgpRel cgpAcq free : E}
    (h1 : ex.sb access qsRel)
    (h2 : ex.rf qsRel qsAcq)
    (h2r : (ex.mode qsRel).isRel = true) (h2a : (ex.mode qsAcq).isAcq = true)
    (h3 : HB ex qsAcq cgpRel)
    (h4 : ex.rf cgpRel cgpAcq)
    (h4r : (ex.mode cgpRel).isRel = true) (h4a : (ex.mode cgpAcq).isAcq = true)
    (h5 : ex.sb cgpAcq free) :
    ¬ Eco ex free access :=
  c.coh access free (reclaim_hb ex h1 h2 h2r h2a h3 h4 h4r h4a h5)

theorem spsc_recycle_hb (ex : RC11Exec E Loc Val)
    {slabUse linkRel peekAcq reuse : E}
    (h1 : ex.sb slabUse linkRel)
    (h2 : ex.rf linkRel peekAcq)
    (h2r : (ex.mode linkRel).isRel = true)
    (h2a : (ex.mode peekAcq).isAcq = true)
    (h3 : ex.sb peekAcq reuse) :
    HB ex slabUse reuse :=
  .trans (.sb h1) (.trans (.sw (.relAcq h2 h2r h2a)) (.sb h3))

theorem spsc_recycle_race_free (ex : RC11Exec E Loc Val) (c : Consistent ex)
    {slabUse linkRel peekAcq reuse : E}
    (h1 : ex.sb slabUse linkRel)
    (h2 : ex.rf linkRel peekAcq)
    (h2r : (ex.mode linkRel).isRel = true)
    (h2a : (ex.mode peekAcq).isAcq = true)
    (h3 : ex.sb peekAcq reuse) :
    ¬ Eco ex reuse slabUse :=
  c.coh slabUse reuse (spsc_recycle_hb ex h1 h2 h2r h2a h3)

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

/-- End-to-end hazard snapshot + filter soundness: any pointer `p` continuously protected
    during a clean `hzsnap` scan passes both the Bloom filter and binary search in `hzmark`,
    given that sorting preserves membership (`hperm`). -/
theorem hzsnap_hzmark_sound (hash : Nat → Nat) {owner : Nat → Nat} {p : Nat}
    {s0 s : Hazard.CState} (sorted : List Nat)
    (start : s0.pos = 0)
    (hnle : s0.snapN = s0.n)
    (hmono : ∀ r, s0.snap r ≤ s0.gen r)
    (pinned : ∃ k, k < s0.n ∧ s0.slot k = some p ∧
      s0.ready (owner k) = true ∧ s0.snapReady (owner k) = true ∧ s0.armed k = false)
    (r : Hazard.CReach owner p s0 s) (done : s.pos = s.snapN)
    (cleanGen : ∀ k, k < s.snapN → s.gen (owner k) = s.snap (owner k))
    (cleanReady : ∀ k, k < s.snapN → s.snapReady (owner k) = true → s.ready (owner k) = true)
    (hs : Sorted sorted) (hperm : ∀ x, x ∈ s.gathered → x ∈ sorted) :
    bloomHas hash sorted (hash p) = true ∧ bsearch sorted.length sorted p = true :=
  hzmark_sound hash sorted p hs
    (hperm p (Hazard.checked_scan_safe start hnle hmono pinned r done cleanGen cleanReady))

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

/-- SPSC recycle queue node: `none` is `&w->freestub`, `some id` is a recycled slab. -/
abbrev QNode := Option Nat

def spscInit : List QNode := [none]

def spscPush (q : List QNode) (id : Nat) : List QNode :=
  q ++ [some id]

/-- Models `slabreuse()`: never pops the tail sentinel and never returns `&w->freestub`. -/
def spscPop : List QNode → Option Nat × List QNode
  | []                => (none, [])
  | [x]               => (none, [x])
  | none :: y :: r    => spscPop (y :: r)
  | some id :: y :: r => (some id, y :: r)

def slabCount : List QNode → Nat
  | []           => 0
  | none :: xs   => slabCount xs
  | some _ :: xs => slabCount xs + 1

theorem spsc_push_nonempty (q : List QNode) (id : Nat) :
    spscPush q id ≠ [] := by
  cases q with
  | nil => intro h; cases h
  | cons _ _ => intro h; cases h

theorem spsc_pop_nonempty : ∀ (q : List QNode), q ≠ [] → (spscPop q).2 ≠ []
  | [], h => absurd rfl h
  | [_], _ => fun h => nomatch h
  | none :: y :: r, _ => spsc_pop_nonempty (y :: r) (fun h => nomatch h)
  | some _ :: _ :: _, _ => fun h => nomatch h

theorem spsc_push_count : ∀ (q : List QNode) (id : Nat),
    slabCount (spscPush q id) = slabCount q + 1
  | [], _ => rfl
  | none :: xs, id => spsc_push_count xs id
  | some _ :: xs, id => by
    show slabCount (spscPush xs id) + 1 = (slabCount xs + 1) + 1
    rw [spsc_push_count xs id]

theorem spsc_pop_conserves : ∀ (q : List QNode),
    slabCount (spscPop q).2 + (match (spscPop q).1 with | none => 0 | some _ => 1) = slabCount q
  | [] => rfl
  | [_] => Nat.add_zero _
  | none :: y :: r => spsc_pop_conserves (y :: r)
  | some _ :: _ :: _ => rfl

end Slab

/-! ## 6. Three-Bitmap Slot Lifecycle (`slotclaim`, `rdregister`, `teardown`, `reapdead`) -/

namespace Slot

/-- Single-slot projection of `g->used`, `g->ready`, `g->dead` plus thread/monitor ownership:
    `live` = owned by a reader thread; `reaping` = popped by `xchg(&g->dead, 0)` for `draininl`/`slotflush`;
    `clearing` = in `freed`, awaiting `g->ready &= ~freed` then `g->used &= ~freed`. -/
structure State where
  used     : Bool
  ready    : Bool
  dead     : Bool
  live     : Bool
  reaping  : Bool
  clearing : Bool

def init : State where
  used     := false
  ready    := false
  dead     := false
  live     := false
  reaping  := false
  clearing := false

inductive Step : State → State → Prop where
  | claim (s : State) (hFree : s.used = false) :
      Step s { s with used := true, live := true }
  | regFail (s : State) (hUsed : s.used = true) (hLive : s.live = true) (hNR : s.ready = false) :
      Step s { s with used := false, live := false }
  | regReady (s : State) (hUsed : s.used = true) (hLive : s.live = true) (hNR : s.ready = false) :
      Step s { s with ready := true }
  | teardown (s : State) (hLive : s.live = true) (hReady : s.ready = true) :
      Step s { s with live := false, dead := true }
  | xchgDead (s : State) (hDead : s.dead = true) :
      Step s { s with dead := false, reaping := true }
  | drainOom (s : State) (hReap : s.reaping = true) :
      Step s { s with reaping := false, dead := true }
  | flushDone (s : State) (hReap : s.reaping = true) :
      Step s { s with reaping := false, clearing := true }
  | clearReady (s : State) (hClr : s.clearing = true) (hReady : s.ready = true) :
      Step s { s with ready := false }
  | clearUsed (s : State) (hClr : s.clearing = true) (hNR : s.ready = false) :
      Step s { s with clearing := false, used := false }

inductive Reachable : State → Prop where
  | init : Reachable init
  | step {s s' : State} : Reachable s → Step s s' → Reachable s'

structure Inv (s : State) : Prop where
  ready_used  : s.ready = true → s.used = true
  live_used   : s.live = true → s.used = true
  dead_ready  : s.dead = true → s.ready = true
  reap_ready  : s.reaping = true → s.ready = true
  clear_used  : s.clearing = true → s.used = true
  live_ndead  : s.live = true → s.dead = false
  live_nreap  : s.live = true → s.reaping = false
  live_nclear : s.live = true → s.clearing = false
  dead_nreap  : s.dead = true → s.reaping = false
  dead_nclear : s.dead = true → s.clearing = false
  reap_nclear : s.reaping = true → s.clearing = false

private theorem false_of_used_false {s : State} (h : Inv s) (hu : s.used = false) :
    s.ready = false ∧ s.live = false ∧ s.dead = false ∧
    s.reaping = false ∧ s.clearing = false := by
  have hr : s.ready = false := by
    cases h' : s.ready with
    | false => rfl
    | true => exact Bool.noConfusion (hu.symm.trans (h.ready_used h'))
  have hl : s.live = false := by
    cases h' : s.live with
    | false => rfl
    | true => exact Bool.noConfusion (hu.symm.trans (h.live_used h'))
  have hd : s.dead = false := by
    cases h' : s.dead with
    | false => rfl
    | true => exact Bool.noConfusion (hr.symm.trans (h.dead_ready h'))
  have hp : s.reaping = false := by
    cases h' : s.reaping with
    | false => rfl
    | true => exact Bool.noConfusion (hr.symm.trans (h.reap_ready h'))
  have hc : s.clearing = false := by
    cases h' : s.clearing with
    | false => rfl
    | true => exact Bool.noConfusion (hu.symm.trans (h.clear_used h'))
  exact ⟨hr, hl, hd, hp, hc⟩

theorem inv_step {s s' : State} (h : Inv s) (st : Step s s') : Inv s' := by
  cases st with
  | claim hFree =>
    obtain ⟨hr, _, hd, hp, hc⟩ := false_of_used_false h hFree
    exact ⟨fun _ => rfl, fun _ => rfl, fun e => Bool.noConfusion (hd.symm.trans e),
      fun e => Bool.noConfusion (hp.symm.trans e), fun _ => rfl,
      fun _ => hd, fun _ => hp, fun _ => hc,
      fun e => Bool.noConfusion (hd.symm.trans e),
      fun e => Bool.noConfusion (hd.symm.trans e),
      fun e => Bool.noConfusion (hp.symm.trans e)⟩
  | regFail hUsed hLive hNR =>
    have hd := h.live_ndead hLive
    have hp := h.live_nreap hLive
    have hc := h.live_nclear hLive
    exact ⟨fun e => Bool.noConfusion (hNR.symm.trans e), fun e => Bool.noConfusion e,
      fun e => Bool.noConfusion (hd.symm.trans e),
      fun e => Bool.noConfusion (hp.symm.trans e),
      fun e => Bool.noConfusion (hc.symm.trans e),
      fun e => Bool.noConfusion e, fun e => Bool.noConfusion e, fun e => Bool.noConfusion e,
      fun e => Bool.noConfusion (hd.symm.trans e),
      fun e => Bool.noConfusion (hd.symm.trans e),
      fun e => Bool.noConfusion (hp.symm.trans e)⟩
  | regReady hUsed hLive hNR =>
    exact ⟨fun _ => hUsed, h.live_used, fun _ => rfl, fun _ => rfl, h.clear_used,
      h.live_ndead, h.live_nreap, h.live_nclear, h.dead_nreap, h.dead_nclear, h.reap_nclear⟩
  | teardown hLive hReady =>
    have hp := h.live_nreap hLive
    have hc := h.live_nclear hLive
    exact ⟨h.ready_used, fun e => Bool.noConfusion e, fun _ => hReady, h.reap_ready, h.clear_used,
      fun e => Bool.noConfusion e, fun e => Bool.noConfusion e, fun e => Bool.noConfusion e,
      fun _ => hp, fun _ => hc, h.reap_nclear⟩
  | xchgDead hDead =>
    have hl : s.live = false := by
      cases h' : s.live with
      | false => rfl
      | true => exact Bool.noConfusion ((h.live_ndead h').symm.trans hDead)
    exact ⟨h.ready_used, h.live_used, fun e => Bool.noConfusion e,
      fun _ => h.dead_ready hDead, h.clear_used,
      fun _ => rfl, fun e => Bool.noConfusion (hl.symm.trans e), h.live_nclear,
      fun e => Bool.noConfusion e, fun e => Bool.noConfusion e,
      fun _ => h.dead_nclear hDead⟩
  | drainOom hReap =>
    have hl : s.live = false := by
      cases h' : s.live with
      | false => rfl
      | true => exact Bool.noConfusion ((h.live_nreap h').symm.trans hReap)
    exact ⟨h.ready_used, h.live_used, fun _ => h.reap_ready hReap,
      fun e => Bool.noConfusion e, h.clear_used,
      fun e => Bool.noConfusion (hl.symm.trans e), fun _ => rfl, h.live_nclear,
      fun _ => rfl, fun _ => h.reap_nclear hReap, fun e => Bool.noConfusion e⟩
  | flushDone hReap =>
    have hl : s.live = false := by
      cases h' : s.live with
      | false => rfl
      | true => exact Bool.noConfusion ((h.live_nreap h').symm.trans hReap)
    have hd : s.dead = false := by
      cases h' : s.dead with
      | false => rfl
      | true => exact Bool.noConfusion ((h.dead_nreap h').symm.trans hReap)
    exact ⟨h.ready_used, h.live_used, h.dead_ready, fun e => Bool.noConfusion e,
      fun _ => h.ready_used (h.reap_ready hReap),
      h.live_ndead, fun _ => rfl, fun e => Bool.noConfusion (hl.symm.trans e),
      fun _ => rfl, fun e => Bool.noConfusion (hd.symm.trans e), fun e => Bool.noConfusion e⟩
  | clearReady hClr hReady =>
    have hd : s.dead = false := by
      cases h' : s.dead with
      | false => rfl
      | true => exact Bool.noConfusion ((h.dead_nclear h').symm.trans hClr)
    have hp : s.reaping = false := by
      cases h' : s.reaping with
      | false => rfl
      | true => exact Bool.noConfusion ((h.reap_nclear h').symm.trans hClr)
    exact ⟨fun e => Bool.noConfusion e, h.live_used,
      fun e => Bool.noConfusion (hd.symm.trans e),
      fun e => Bool.noConfusion (hp.symm.trans e), h.clear_used,
      h.live_ndead, h.live_nreap, h.live_nclear, h.dead_nreap, h.dead_nclear, h.reap_nclear⟩
  | clearUsed hClr hNR =>
    have hl : s.live = false := by
      cases h' : s.live with
      | false => rfl
      | true => exact Bool.noConfusion ((h.live_nclear h').symm.trans hClr)
    have hd : s.dead = false := by
      cases h' : s.dead with
      | false => rfl
      | true => exact Bool.noConfusion ((h.dead_nclear h').symm.trans hClr)
    have hp : s.reaping = false := by
      cases h' : s.reaping with
      | false => rfl
      | true => exact Bool.noConfusion ((h.reap_nclear h').symm.trans hClr)
    exact ⟨fun e => Bool.noConfusion (hNR.symm.trans e),
      fun e => Bool.noConfusion (hl.symm.trans e),
      fun e => Bool.noConfusion (hd.symm.trans e),
      fun e => Bool.noConfusion (hp.symm.trans e),
      fun e => Bool.noConfusion e,
      h.live_ndead, h.live_nreap, fun _ => rfl,
      h.dead_nreap, fun _ => rfl, fun _ => rfl⟩

theorem invariants {s : State} (hr : Reachable s) : Inv s := by
  induction hr with
  | init =>
    exact ⟨fun e => Bool.noConfusion e, fun e => Bool.noConfusion e,
      fun e => Bool.noConfusion e, fun e => Bool.noConfusion e,
      fun e => Bool.noConfusion e, fun e => Bool.noConfusion e,
      fun e => Bool.noConfusion e, fun e => Bool.noConfusion e,
      fun e => Bool.noConfusion e, fun e => Bool.noConfusion e,
      fun e => Bool.noConfusion e⟩
  | step _ st ih => exact inv_step ih st

/-- Any slot free for `slotclaim` (`g->used == 0`) has no stale `ready`/`dead` bits
    and no concurrent reader or monitor flush in flight. -/
theorem claim_clean {s : State} (hr : Reachable s) (hFree : s.used = false) :
    s.ready = false ∧ s.live = false ∧ s.dead = false ∧
    s.reaping = false ∧ s.clearing = false :=
  false_of_used_false (invariants hr) hFree

/-- While `reapdead` is running `draininl`/`slotflush`, the slot has no live reader
    and remains pinned in `g->used` and `g->ready`. -/
theorem reap_exclusive {s : State} (hr : Reachable s) (hReap : s.reaping = true) :
    s.live = false ∧ s.used = true ∧ s.ready = true := by
  have inv := invariants hr
  have hl : s.live = false := by
    cases h' : s.live with
    | false => rfl
    | true => exact Bool.noConfusion ((inv.live_nreap h').symm.trans hReap)
  exact ⟨hl, inv.ready_used (inv.reap_ready hReap), inv.reap_ready hReap⟩

/-- Non-vacuity witness: full lifecycle including `draininl` OOM retry, two-step release, and reuse. -/
theorem cycle_with_oom_reachable :
    ∃ s : State, Reachable s ∧ s.used = true ∧ s.live = true ∧ s.ready = false := by
  have h0 : Reachable init := .init
  have h1 := h0.step (.claim _ rfl)
  have h2 := h1.step (.regReady _ rfl rfl rfl)
  have h3 := h2.step (.teardown _ rfl rfl)
  have h4 := h3.step (.xchgDead _ rfl)
  have h5 := h4.step (.drainOom _ rfl)
  have h6 := h5.step (.xchgDead _ rfl)
  have h7 := h6.step (.flushDone _ rfl)
  have h8 := h7.step (.clearReady _ rfl rfl)
  have h9 := h8.step (.clearUsed _ rfl rfl)
  have h10 := h9.step (.claim _ rfl)
  exact ⟨_, h10, rfl, rfl, rfl⟩

end Slot

#print axioms Quorum.reclaim_safe
#print axioms Quorum.no_lost_wakeup
#print axioms Quorum.reclaim_reachable
#print axioms Quorum.blocked_monitor_wakes
#print axioms Hazard.checked_scan_safe
#print axioms Hazard.pinned_is_seen
#print axioms Hazard.downward_move_missed
#print axioms Weak.dekker_membarrier
#print axioms Weak.off_is_late
#print axioms Weak.moved_is_late
#print axioms Weak.hazard_is_seen
#print axioms Weak.reclaim_hb
#print axioms Weak.hzsnap_dirty_hb
#print axioms Weak.hzsnap_sees_bump
#print axioms Weak.wake_monsleep_mo
#print axioms Weak.slot_reuse_hb
#print axioms Weak.consistent_nonvacuous
#print axioms Weak.rc11_no_use_after_free
#print axioms Weak.spsc_recycle_hb
#print axioms Weak.spsc_recycle_race_free
#print axioms Filter.bloom_no_false_negatives
#print axioms Filter.bsearch_sound
#print axioms Filter.hzmark_sound
#print axioms Filter.hzsnap_hzmark_sound
#print axioms Slab.slabrun_partition
#print axioms Slab.spsc_push_nonempty
#print axioms Slab.spsc_pop_nonempty
#print axioms Slab.spsc_push_count
#print axioms Slab.spsc_pop_conserves
#print axioms Slot.claim_clean
#print axioms Slot.reap_exclusive
#print axioms Slot.cycle_with_oom_reachable

end Xrcu
