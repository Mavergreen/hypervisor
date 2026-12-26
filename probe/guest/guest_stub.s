; 16-bit real-mode guest stub mapped at GPA 0x1000, entered with CS:IP = 0:0x1000.
; Bytes the probe writes into the guest page:
;   0F A2   cpuid   -> VM exit, reason 10. RIP stays at 0x1000; length field says 2.
;   F4      hlt     -> VM exit, reason 12 (the probe asks for HLT exiting).
; VM exits are fault-like: the CPU does not advance RIP. The client does.
;   43      inc %bx -> no exit; proves guest registers are loaded and saved.
;   F4      hlt     -> VM exit, reason 12, RIP 0x1004.
;   0F 22 D0  mov %eax, %cr2 -> no exit; CR2 is not a VMCS field.
;   F4      hlt     -> VM exit, reason 12, RIP 0x1008.
