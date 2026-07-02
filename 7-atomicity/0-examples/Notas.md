Hay que entender las instructiones a nivel hardware.

Por ehemplo a++ -> se traduce a: LOAD -> ADD -> STORE

Primero cargas la variable (load) en los fas REGISTERS, despues add 1, despues guardas la variable de vuelta en la ram

BASICAMENTE HAY QUE ENTENDER QUE:

Las variables viven en la RAM. Las operaciones se ejecutan en los Registros
Moverse de RAM a registro es muy lento.

Si dos threads hacen store de la misma ram al mismo tiempo, uno overwrite el otro y se pierde algo. Piensa que el LOAD y STTORE son las operaciones lentas,
add es una operacion rapida, por tanto es muy posible que los stores se sobreescriban

IMPORATANTE: REGISTERS are not CACHE

REGISTERS ARE even faster than cache. In those, only mathematical operations are performed (ADD,SUB,MUL,AND,XOR,SHL)

# ENTENDER TIPOS DE OPERACIONES DE UNA CPU 

## Data Movement (Load / Store)
MOV, PUSH, POP

Mueven datos de la RAM a los registros de la CPU. Los registros de la CPU tienen nombres como  EAX, EBX, RCX
MOV EAX, [address_of_x]  ; "LOAD the value of x from RAM into register EAX"

## Arithmetic and Logic
ADD, SUB, MUL, AND, XOR, SHL (shift left)

Perform math or bit operations. Fastest instructions

## Control flow or branching 
JMP (Jump), JE (Jump if Equal), JNE (Jump if Not Equal), CALL, RET

Controlan que linea de codigo la CPU ejecutara despues. los if/elses funcionan porque se traducen a esto

## Synchronization (The Atomics)
LOCK XADD, LOCK CMPXCHG, MFENCE

They bypass the normal rules.
They force the CPU to lock the hardware memory bus or stall the pipeline to guarantee safe data sharing between multiple core

Las isntrucciones atomicas son caras.