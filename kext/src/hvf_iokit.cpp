#include <IOKit/IOLib.h>
#include <IOKit/IOService.h>
#include <IOKit/IOUserClient.h>
#include <IOKit/IOMessage.h>
#include <IOKit/pwr_mgt/RootDomain.h>
#include <kern/locks.h>
#include <kern/task.h>
#include <libkern/libkern.h>
#include <sys/errno.h>
#include <sys/systm.h>
#include <string.h>

#include "hvf_vmx.h"
#include "hvf_count.h"
#include "hvf_ioctl.h"

/* Lock ordering (strictly enforced across all paths):
 *   1. HVFService::fClientsLock
 *   2. HVFUserClient::fVmLock
 *   3. HVFUserClient::fVcpuLock[0 .. HVF_MAX_VCPU - 1] (ascending)
 *   4. hvf_vm::ept_lock (inside hvf_vmx.c / hvf_run.c)
 *
 * HVF_SEL_VCPU_KICK takes no lock and never dereferences fVm; it touches
 * only fKickFlag[] and fInRun[] owned directly by HVFUserClient.
 *
 * fVm changes only while holding BOTH fVmLock AND all fVcpuLock[0..N-1],
 * so holding either fVmLock or any fVcpuLock[i] guarantees fVm stays valid.
 */

class HVFUserClient;

class HVFService : public IOService {
    OSDeclareDefaultStructors(HVFService)

public:
    virtual bool start(IOService *provider);
    virtual void stop(IOService *provider);
    virtual void free(void);

    lck_grp_t *lockGroup(void) const { return fLockGrp; }

    void     attachClient(HVFUserClient *client);
    void     detachClient(HVFUserClient *client);
    IOReturn claimTaskVm(HVFUserClient *client);
    void     releaseTaskVm(HVFUserClient *client);

private:
    static IOReturn sleepHandler(void *target, void *refCon, UInt32 messageType,
                                 IOService *provider, void *messageArgument,
                                 vm_size_t argSize);
    void handleSleep(int sleeping);

    lck_grp_t     *fLockGrp;
    lck_mtx_t     *fClientsLock;
    IONotifier    *fSleepNotifier;
    HVFUserClient *fClientsHead;
    uint32_t       fActiveVmCount;
    bool           fVmxInited;
    bool           fCountInited;
};

class HVFUserClient : public IOUserClient {
    OSDeclareDefaultStructors(HVFUserClient)

    friend class HVFService;

public:
    virtual bool initWithTask(task_t owningTask, void *securityToken,
                              UInt32 type, OSDictionary *properties);
    virtual bool initWithTask(task_t owningTask, void *securityToken,
                              UInt32 type);
    virtual bool start(IOService *provider);
    virtual void stop(IOService *provider);
    virtual void free(void);

    virtual IOReturn clientClose(void);
    virtual IOReturn clientDied(void);

    virtual IOReturn externalMethod(uint32_t selector,
                                    IOExternalMethodArguments *arguments,
                                    IOExternalMethodDispatch *dispatch,
                                    OSObject *target, void *reference);

private:
    bool vmDestroyLocked(void);
    void clearVmcsForSleep(void);
    void teardown(void);

    static IOReturn errnoToIOReturn(int err);
    static IOReturn sVmCreate(OSObject *target, void *ref, IOExternalMethodArguments *args);
    static IOReturn sVmDestroy(OSObject *target, void *ref, IOExternalMethodArguments *args);
    static IOReturn sVmMap(OSObject *target, void *ref, IOExternalMethodArguments *args);
    static IOReturn sVmUnmap(OSObject *target, void *ref, IOExternalMethodArguments *args);
    static IOReturn sVmProtect(OSObject *target, void *ref, IOExternalMethodArguments *args);
    static IOReturn sVcpuCreate(OSObject *target, void *ref, IOExternalMethodArguments *args);
    static IOReturn sVcpuDestroy(OSObject *target, void *ref, IOExternalMethodArguments *args);
    static IOReturn sCapRead(OSObject *target, void *ref, IOExternalMethodArguments *args);
    static IOReturn sRawCaps(OSObject *target, void *ref, IOExternalMethodArguments *args);
    static IOReturn sVcpuKick(OSObject *target, void *ref, IOExternalMethodArguments *args);
    static IOReturn sVcpuCall(OSObject *target, void *ref, IOExternalMethodArguments *args);

    IOReturn doVmCreate(void);
    IOReturn doVmDestroy(void);
    IOReturn doVmMap(const struct hvf_map_args *a);
    IOReturn doVmUnmap(const struct hvf_map_args *a);
    IOReturn doVmProtect(const struct hvf_map_args *a);
    IOReturn doVcpuCreate(struct hvf_vcpu_args *out);
    IOReturn doVcpuDestroy(const struct hvf_vcpu_args *in);
    IOReturn doVcpuCall(uint32_t selector, IOExternalMethodArguments *args);
    IOReturn doVcpuCallLocked(uint32_t selector, uint32_t vcpu,
                              IOExternalMethodArguments *args);

    task_t            fTask;
    HVFService       *fProvider;
    struct hvf_vm    *fVm;
    lck_mtx_t        *fVmLock;
    lck_mtx_t        *fVcpuLock[HVF_MAX_VCPU];
    volatile int      fDying[HVF_MAX_VCPU];
    volatile uint32_t fKickFlag[HVF_MAX_VCPU];
    volatile int      fInRun[HVF_MAX_VCPU];
    HVFUserClient    *fNext;
    HVFUserClient    *fPrev;
    bool              fAttached;
    bool              fHasVm;
    bool              fClosing;

    static const IOExternalMethodDispatch sMethods[HVF_SEL_COUNT];
};

/* ---- HVFService ------------------------------------------------------- */

OSDefineMetaClassAndStructors(HVFService, IOService)

bool HVFService::start(IOService *provider) {
    if (!IOService::start(provider))
        return false;

    fLockGrp = lck_grp_alloc_init("hvf", LCK_GRP_ATTR_NULL);
    if (!fLockGrp)
        goto fail;

    fClientsLock = lck_mtx_alloc_init(fLockGrp, LCK_ATTR_NULL);
    if (!fClientsLock)
        goto fail;

    if (hvf_vmx_global_init() != 0)
        goto fail;
    fVmxInited = true;

    if (hvf_count_init() != 0)
        goto fail;
    fCountInited = true;

    fSleepNotifier = registerSleepWakeInterest(&HVFService::sleepHandler, this, NULL);
    if (!fSleepNotifier)
        goto fail;

    registerService();
    IOLog("hvf: HVFService started\n");
    return true;

fail:
    if (fSleepNotifier) {
        fSleepNotifier->remove();
        fSleepNotifier = NULL;
    }
    if (fCountInited) {
        hvf_count_fini();
        fCountInited = false;
    }
    if (fVmxInited) {
        hvf_vmx_global_fini();
        fVmxInited = false;
    }
    IOService::stop(provider);
    return false;
}

void HVFService::stop(IOService *provider) {
    if (fSleepNotifier) {
        fSleepNotifier->remove();
        fSleepNotifier = NULL;
    }
    if (fCountInited) {
        hvf_count_fini();
        fCountInited = false;
    }
    if (fVmxInited) {
        hvf_vmx_global_fini();
        fVmxInited = false;
    }
    IOLog("hvf: HVFService stopped\n");
    IOService::stop(provider);
}

void HVFService::free(void) {
    if (fClientsLock && fLockGrp) {
        lck_mtx_free(fClientsLock, fLockGrp);
        fClientsLock = NULL;
    }
    if (fLockGrp) {
        lck_grp_free(fLockGrp);
        fLockGrp = NULL;
    }
    IOService::free();
}

void HVFService::attachClient(HVFUserClient *client) {
    lck_mtx_lock(fClientsLock);
    client->fPrev = NULL;
    client->fNext = fClientsHead;
    if (fClientsHead)
        fClientsHead->fPrev = client;
    fClientsHead = client;
    client->fAttached = true;
    lck_mtx_unlock(fClientsLock);
}

void HVFService::detachClient(HVFUserClient *client) {
    lck_mtx_lock(fClientsLock);
    if (client->fHasVm) {
        client->fHasVm = false;
        if (fActiveVmCount > 0)
            fActiveVmCount--;
    }
    if (client->fAttached) {
        if (client->fPrev)
            client->fPrev->fNext = client->fNext;
        else
            fClientsHead = client->fNext;
        if (client->fNext)
            client->fNext->fPrev = client->fPrev;
        client->fPrev = NULL;
        client->fNext = NULL;
        client->fAttached = false;
    }
    lck_mtx_unlock(fClientsLock);
}

IOReturn HVFService::claimTaskVm(HVFUserClient *client) {
    IOReturn ret = kIOReturnSuccess;
    lck_mtx_lock(fClientsLock);
    if (!client->fAttached) {
        ret = kIOReturnNotOpen;
    } else if (client->fHasVm) {
        ret = kIOReturnBusy;
    } else {
        for (HVFUserClient *c = fClientsHead; c; c = c->fNext) {
            if (c->fHasVm && c->fTask == client->fTask) {
                ret = kIOReturnBusy;
                break;
            }
        }
        if (ret == kIOReturnSuccess) {
            if (fActiveVmCount >= HVF_MAX_VM) {
                ret = kIOReturnNoResources;
            } else {
                client->fHasVm = true;
                fActiveVmCount++;
            }
        }
    }
    lck_mtx_unlock(fClientsLock);
    return ret;
}

void HVFService::releaseTaskVm(HVFUserClient *client) {
    lck_mtx_lock(fClientsLock);
    if (client->fHasVm) {
        client->fHasVm = false;
        if (fActiveVmCount > 0)
            fActiveVmCount--;
    }
    lck_mtx_unlock(fClientsLock);
}

IOReturn HVFService::sleepHandler(void *target, void *refCon, UInt32 messageType,
                                  IOService *provider, void *messageArgument,
                                  vm_size_t argSize) {
    (void)refCon; (void)provider; (void)messageArgument; (void)argSize;
    HVFService *self = static_cast<HVFService *>(target);
    if (!self)
        return kIOReturnSuccess;
    if (messageType == kIOMessageSystemWillSleep)
        self->handleSleep(1);
    else if (messageType == kIOMessageSystemHasPoweredOn)
        self->handleSleep(0);
    return kIOReturnSuccess;
}

void HVFService::handleSleep(int sleeping) {
    lck_mtx_lock(fClientsLock);
    hvf_vmx_set_sleeping(sleeping);
    if (sleeping) {
        for (HVFUserClient *c = fClientsHead; c; c = c->fNext)
            c->clearVmcsForSleep();
    }
    lck_mtx_unlock(fClientsLock);
}

/* ---- HVFUserClient ---------------------------------------------------- */

OSDefineMetaClassAndStructors(HVFUserClient, IOUserClient)

const IOExternalMethodDispatch HVFUserClient::sMethods[HVF_SEL_COUNT] = {
    /* HVF_SEL_VM_CREATE */      { &HVFUserClient::sVmCreate,    0, 0,                               0, 0 },
    /* HVF_SEL_VM_DESTROY */     { &HVFUserClient::sVmDestroy,   0, 0,                               0, 0 },
    /* HVF_SEL_VM_MAP */         { &HVFUserClient::sVmMap,       0, sizeof(struct hvf_map_args),     0, 0 },
    /* HVF_SEL_VM_UNMAP */       { &HVFUserClient::sVmUnmap,     0, sizeof(struct hvf_map_args),     0, 0 },
    /* HVF_SEL_VM_PROTECT */     { &HVFUserClient::sVmProtect,   0, sizeof(struct hvf_map_args),     0, 0 },
    /* HVF_SEL_VCPU_CREATE */    { &HVFUserClient::sVcpuCreate,  0, 0,                               0, sizeof(struct hvf_vcpu_args) },
    /* HVF_SEL_VCPU_DESTROY */   { &HVFUserClient::sVcpuDestroy, 0, sizeof(struct hvf_vcpu_args),    0, 0 },
    /* HVF_SEL_REG_READ */       { &HVFUserClient::sVcpuCall,    0, sizeof(struct hvf_reg_args),     0, sizeof(struct hvf_reg_args) },
    /* HVF_SEL_REG_WRITE */      { &HVFUserClient::sVcpuCall,    0, sizeof(struct hvf_reg_args),     0, 0 },
    /* HVF_SEL_VMCS_READ */      { &HVFUserClient::sVcpuCall,    0, sizeof(struct hvf_vmcs_args),    0, sizeof(struct hvf_vmcs_args) },
    /* HVF_SEL_VMCS_WRITE */     { &HVFUserClient::sVcpuCall,    0, sizeof(struct hvf_vmcs_args),    0, 0 },
    /* HVF_SEL_CAP_READ */       { &HVFUserClient::sCapRead,     0, sizeof(struct hvf_cap_args),     0, sizeof(struct hvf_cap_args) },
    /* HVF_SEL_VCPU_RUN */       { &HVFUserClient::sVcpuCall,    0, sizeof(struct hvf_run_args),     0, sizeof(struct hvf_run_args) },
    /* HVF_SEL_VCPU_KICK */      { &HVFUserClient::sVcpuKick,    0, sizeof(struct hvf_vcpu_args),    0, 0 },
    /* HVF_SEL_MSR_READ */       { &HVFUserClient::sVcpuCall,    0, sizeof(struct hvf_msr_args),     0, sizeof(struct hvf_msr_args) },
    /* HVF_SEL_MSR_WRITE */      { &HVFUserClient::sVcpuCall,    0, sizeof(struct hvf_msr_args),     0, 0 },
    /* HVF_SEL_MSR_NATIVE */     { &HVFUserClient::sVcpuCall,    0, sizeof(struct hvf_msr_args),     0, 0 },
    /* HVF_SEL_FPSTATE_READ */   { &HVFUserClient::sVcpuCall,    0, sizeof(struct hvf_fpstate_args), 0, 0 },
    /* HVF_SEL_FPSTATE_WRITE */  { &HVFUserClient::sVcpuCall,    0, sizeof(struct hvf_fpstate_args), 0, 0 },
    /* HVF_SEL_INVALIDATE_TLB */ { &HVFUserClient::sVcpuCall,    0, sizeof(struct hvf_vcpu_args),    0, 0 },
    /* HVF_SEL_EXEC_TIME */      { &HVFUserClient::sVcpuCall,    0, sizeof(struct hvf_reg_args),     0, sizeof(struct hvf_reg_args) },
    /* HVF_SEL_RAW_CAPS */       { &HVFUserClient::sRawCaps,     0, 0,                               0, sizeof(struct hvf_rawcaps) },
};

bool HVFUserClient::initWithTask(task_t owningTask, void *securityToken,
                                 UInt32 type, OSDictionary *properties) {
    /* Non-root callers are intentionally allowed; wired-RAM cap and 1-VM-per-task
     * limit bound resource usage. */
    if (!IOUserClient::initWithTask(owningTask, securityToken, type, properties))
        return false;
    if (!fTask && owningTask) {
        task_reference(owningTask);
        fTask = owningTask;
    }
    return true;
}

bool HVFUserClient::initWithTask(task_t owningTask, void *securityToken,
                                 UInt32 type) {
    if (!IOUserClient::initWithTask(owningTask, securityToken, type))
        return false;
    if (!fTask && owningTask) {
        task_reference(owningTask);
        fTask = owningTask;
    }
    return true;
}

bool HVFUserClient::start(IOService *provider) {
    if (!IOUserClient::start(provider))
        return false;

    HVFService *svc = OSDynamicCast(HVFService, provider);
    if (!svc || !svc->lockGroup()) {
        IOUserClient::stop(provider);
        return false;
    }

    svc->retain();
    fProvider = svc;

    lck_grp_t *grp = fProvider->lockGroup();
    fVmLock = lck_mtx_alloc_init(grp, LCK_ATTR_NULL);
    if (!fVmLock) {
        IOUserClient::stop(provider);
        return false;
    }
    for (uint32_t i = 0; i < HVF_MAX_VCPU; i++) {
        fVcpuLock[i] = lck_mtx_alloc_init(grp, LCK_ATTR_NULL);
        if (!fVcpuLock[i]) {
            IOUserClient::stop(provider);
            return false;
        }
    }

    fProvider->attachClient(this);
    return true;
}

bool HVFUserClient::vmDestroyLocked(void) {
    if (!fVm)
        return false;
    for (uint32_t i = 0; i < HVF_MAX_VCPU; i++) {
        fDying[i] = 1;
        hvf_vmx_vcpu_kick_slot(fKickFlag, fInRun, i);
    }
    for (uint32_t i = 0; i < HVF_MAX_VCPU; i++)
        lck_mtx_lock(fVcpuLock[i]);
    hvf_vmx_vm_destroy(fVm);
    fVm = NULL;
    for (uint32_t i = 0; i < HVF_MAX_VCPU; i++) {
        fDying[i] = 0;
        lck_mtx_unlock(fVcpuLock[i]);
    }
    return true;
}

void HVFUserClient::clearVmcsForSleep(void) {
    if (!fVmLock)
        return;
    lck_mtx_lock(fVmLock);
    if (fVm) {
        for (uint32_t i = 0; i < HVF_MAX_VCPU; i++)
            hvf_vmx_vcpu_kick_slot(fKickFlag, fInRun, i);
        for (uint32_t i = 0; i < HVF_MAX_VCPU; i++)
            lck_mtx_lock(fVcpuLock[i]);
        hvf_vmx_vm_clear_all(fVm);
        for (uint32_t i = 0; i < HVF_MAX_VCPU; i++)
            lck_mtx_unlock(fVcpuLock[i]);
    }
    lck_mtx_unlock(fVmLock);
}

void HVFUserClient::teardown(void) {
    if (fVmLock) {
        lck_mtx_lock(fVmLock);
        fClosing = true;
        vmDestroyLocked();
        lck_mtx_unlock(fVmLock);
    }
    if (fProvider)
        fProvider->detachClient(this);
}

IOReturn HVFUserClient::clientClose(void) {
    teardown();
    if (!isInactive())
        terminate();
    return kIOReturnSuccess;
}

IOReturn HVFUserClient::clientDied(void) {
    return clientClose();
}

void HVFUserClient::stop(IOService *provider) {
    teardown();
    IOUserClient::stop(provider);
}

void HVFUserClient::free(void) {
    lck_grp_t *grp = fProvider ? fProvider->lockGroup() : NULL;
    if (grp) {
        for (uint32_t i = 0; i < HVF_MAX_VCPU; i++) {
            if (fVcpuLock[i]) {
                lck_mtx_free(fVcpuLock[i], grp);
                fVcpuLock[i] = NULL;
            }
        }
        if (fVmLock) {
            lck_mtx_free(fVmLock, grp);
            fVmLock = NULL;
        }
    }
    if (fProvider) {
        fProvider->release();
        fProvider = NULL;
    }
    if (fTask) {
        task_deallocate(fTask);
        fTask = NULL;
    }
    IOUserClient::free();
}

IOReturn HVFUserClient::errnoToIOReturn(int err) {
    switch (err) {
    case 0:      return kIOReturnSuccess;
    case ENOMEM: return kIOReturnNoMemory;
    case EINVAL: return kIOReturnBadArgument;
    case EBUSY:  return kIOReturnBusy;
    case EPERM:  return kIOReturnNotPermitted;
    default:     return kIOReturnError;
    }
}

IOReturn HVFUserClient::externalMethod(uint32_t selector,
                                       IOExternalMethodArguments *arguments,
                                       IOExternalMethodDispatch *dispatch,
                                       OSObject *target, void *reference) {
    if (!arguments)
        return kIOReturnBadArgument;
    if (selector >= HVF_SEL_COUNT)
        return kIOReturnUnsupported;
    const IOExternalMethodDispatch *d = &sMethods[selector];
    /* Reject out-of-line descriptors (where structureInput/Output is NULL
     * even though the descriptor length matches checkStructure*Size). */
    if ((d->checkStructureInputSize > 0 && !arguments->structureInput) ||
        (d->checkStructureOutputSize > 0 && !arguments->structureOutput))
        return kIOReturnBadArgument;
    dispatch = const_cast<IOExternalMethodDispatch *>(d);
    target = this;
    reference = reinterpret_cast<void *>(static_cast<uintptr_t>(selector));
    return IOUserClient::externalMethod(selector, arguments, dispatch, target, reference);
}

IOReturn HVFUserClient::doVmCreate(void) {
    if (!fProvider)
        return kIOReturnNotOpen;

    /* Acquire fClientsLock before fVmLock to respect global lock order. */
    IOReturn r = fProvider->claimTaskVm(this);
    if (r != kIOReturnSuccess)
        return r;

    lck_mtx_lock(fVmLock);
    if (fClosing || fVm) {
        bool closing = fClosing;
        lck_mtx_unlock(fVmLock);
        fProvider->releaseTaskVm(this);
        return closing ? kIOReturnNotOpen : kIOReturnBusy;
    }

    for (uint32_t i = 0; i < HVF_MAX_VCPU; i++) {
        fDying[i] = 0;
        fKickFlag[i] = 0;
        fInRun[i] = 0;
    }

    struct hvf_vm *vm = NULL;
    if (hvf_vmx_vm_create(&vm, fKickFlag, fInRun) != 0) {
        lck_mtx_unlock(fVmLock);
        fProvider->releaseTaskVm(this);
        return kIOReturnNoMemory;
    }

    for (uint32_t i = 0; i < HVF_MAX_VCPU; i++)
        lck_mtx_lock(fVcpuLock[i]);
    fVm = vm;
    for (uint32_t i = 0; i < HVF_MAX_VCPU; i++)
        lck_mtx_unlock(fVcpuLock[i]);

    lck_mtx_unlock(fVmLock);
    return kIOReturnSuccess;
}

IOReturn HVFUserClient::doVmDestroy(void) {
    lck_mtx_lock(fVmLock);
    bool destroyed = vmDestroyLocked();
    lck_mtx_unlock(fVmLock);
    if (destroyed && fProvider)
        fProvider->releaseTaskVm(this);
    return kIOReturnSuccess;
}

IOReturn HVFUserClient::doVmMap(const struct hvf_map_args *a) {
    if (current_task() != fTask)
        return kIOReturnNotPermitted;
    lck_mtx_lock(fVmLock);
    if (!fVm) {
        lck_mtx_unlock(fVmLock);
        return kIOReturnBadArgument;
    }
    int err = hvf_vmx_vm_map(fVm, a->uva, a->gpa, a->size, a->flags, fTask);
    lck_mtx_unlock(fVmLock);
    return errnoToIOReturn(err);
}

IOReturn HVFUserClient::doVmUnmap(const struct hvf_map_args *a) {
    if (current_task() != fTask)
        return kIOReturnNotPermitted;
    lck_mtx_lock(fVmLock);
    if (!fVm) {
        lck_mtx_unlock(fVmLock);
        return kIOReturnBadArgument;
    }
    int err = hvf_vmx_vm_unmap(fVm, a->gpa, a->size);
    lck_mtx_unlock(fVmLock);
    return errnoToIOReturn(err);
}

IOReturn HVFUserClient::doVmProtect(const struct hvf_map_args *a) {
    lck_mtx_lock(fVmLock);
    if (!fVm) {
        lck_mtx_unlock(fVmLock);
        return kIOReturnBadArgument;
    }
    int fail = hvf_vmx_vm_protect(fVm, a->gpa, a->size, a->flags);
    lck_mtx_unlock(fVmLock);
    return fail ? kIOReturnBadArgument : kIOReturnSuccess;
}

IOReturn HVFUserClient::doVcpuCreate(struct hvf_vcpu_args *out) {
    bzero(out, sizeof(*out));
    lck_mtx_lock(fVmLock);
    if (!fVm) {
        lck_mtx_unlock(fVmLock);
        return kIOReturnBadArgument;
    }
    int fail = hvf_vmx_vcpu_create(fVm, &out->vcpu);
    lck_mtx_unlock(fVmLock);
    return fail ? kIOReturnNoMemory : kIOReturnSuccess;
}

IOReturn HVFUserClient::doVcpuDestroy(const struct hvf_vcpu_args *in) {
    uint32_t vcpu = in->vcpu;
    if (vcpu >= HVF_MAX_VCPU)
        return kIOReturnBadArgument;
    lck_mtx_lock(fVmLock);
    if (!fVm) {
        lck_mtx_unlock(fVmLock);
        return kIOReturnBadArgument;
    }
    fDying[vcpu] = 1;
    hvf_vmx_vcpu_kick_slot(fKickFlag, fInRun, vcpu);
    lck_mtx_lock(fVcpuLock[vcpu]);
    hvf_vmx_vcpu_destroy(fVm, vcpu);
    fDying[vcpu] = 0;
    lck_mtx_unlock(fVcpuLock[vcpu]);
    lck_mtx_unlock(fVmLock);
    return kIOReturnSuccess;
}

IOReturn HVFUserClient::doVcpuCallLocked(uint32_t selector, uint32_t vcpu,
                                         IOExternalMethodArguments *args) {
    if (!fVm)
        return kIOReturnBadArgument;

    switch (selector) {
    case HVF_SEL_REG_READ: {
        const struct hvf_reg_args *in =
            static_cast<const struct hvf_reg_args *>(args->structureInput);
        struct hvf_reg_args *out =
            static_cast<struct hvf_reg_args *>(args->structureOutput);
        *out = *in;
        return hvf_vmx_reg_read(fVm, vcpu, in->reg, &out->value)
             ? kIOReturnBadArgument : kIOReturnSuccess;
    }
    case HVF_SEL_REG_WRITE: {
        const struct hvf_reg_args *in =
            static_cast<const struct hvf_reg_args *>(args->structureInput);
        return hvf_vmx_reg_write(fVm, vcpu, in->reg, in->value)
             ? kIOReturnBadArgument : kIOReturnSuccess;
    }
    case HVF_SEL_VMCS_READ: {
        const struct hvf_vmcs_args *in =
            static_cast<const struct hvf_vmcs_args *>(args->structureInput);
        struct hvf_vmcs_args *out =
            static_cast<struct hvf_vmcs_args *>(args->structureOutput);
        *out = *in;
        return hvf_vmx_vmcs_read(fVm, vcpu, in->field, &out->value)
             ? kIOReturnBadArgument : kIOReturnSuccess;
    }
    case HVF_SEL_VMCS_WRITE: {
        const struct hvf_vmcs_args *in =
            static_cast<const struct hvf_vmcs_args *>(args->structureInput);
        return hvf_vmx_vmcs_write(fVm, vcpu, in->field, in->value)
             ? kIOReturnBadArgument : kIOReturnSuccess;
    }
    case HVF_SEL_MSR_READ: {
        const struct hvf_msr_args *in =
            static_cast<const struct hvf_msr_args *>(args->structureInput);
        struct hvf_msr_args *out =
            static_cast<struct hvf_msr_args *>(args->structureOutput);
        *out = *in;
        return hvf_vmx_msr_read(fVm, vcpu, in->msr, &out->value)
             ? kIOReturnBadArgument : kIOReturnSuccess;
    }
    case HVF_SEL_MSR_WRITE: {
        const struct hvf_msr_args *in =
            static_cast<const struct hvf_msr_args *>(args->structureInput);
        return hvf_vmx_msr_write(fVm, vcpu, in->msr, in->value)
             ? kIOReturnBadArgument : kIOReturnSuccess;
    }
    case HVF_SEL_MSR_NATIVE: {
        const struct hvf_msr_args *in =
            static_cast<const struct hvf_msr_args *>(args->structureInput);
        return hvf_vmx_msr_native(fVm, vcpu, in->msr, in->value != 0)
             ? kIOReturnBadArgument : kIOReturnSuccess;
    }
    case HVF_SEL_FPSTATE_READ:
    case HVF_SEL_FPSTATE_WRITE: {
        const struct hvf_fpstate_args *in =
            static_cast<const struct hvf_fpstate_args *>(args->structureInput);
        if (current_task() != fTask)
            return kIOReturnNotPermitted;
        if (in->size < 512 || in->size > 4096)
            return kIOReturnBadArgument;
        void *buf = IOMalloc(4096);
        if (!buf)
            return kIOReturnNoMemory;
        bzero(buf, 4096);
        IOReturn ret = kIOReturnSuccess;
        if (selector == HVF_SEL_FPSTATE_WRITE) {
            if (copyin(static_cast<user_addr_t>(in->uaddr), buf, in->size) != 0)
                ret = kIOReturnError;
            else if (hvf_vmx_fpstate_write(fVm, vcpu, buf, in->size) != 0)
                ret = kIOReturnBadArgument;
        } else {
            if (hvf_vmx_fpstate_read(fVm, vcpu, buf, in->size) != 0)
                ret = kIOReturnBadArgument;
            else if (copyout(buf, static_cast<user_addr_t>(in->uaddr), in->size) != 0)
                ret = kIOReturnError;
        }
        IOFree(buf, 4096);
        return ret;
    }
    case HVF_SEL_INVALIDATE_TLB:
        return hvf_vmx_invalidate_tlb(fVm, vcpu)
             ? kIOReturnBadArgument : kIOReturnSuccess;
    case HVF_SEL_EXEC_TIME: {
        const struct hvf_reg_args *in =
            static_cast<const struct hvf_reg_args *>(args->structureInput);
        struct hvf_reg_args *out =
            static_cast<struct hvf_reg_args *>(args->structureOutput);
        *out = *in;
        return hvf_vmx_exec_time(fVm, vcpu, &out->value)
             ? kIOReturnBadArgument : kIOReturnSuccess;
    }
    case HVF_SEL_VCPU_RUN: {
        const struct hvf_run_args *in =
            static_cast<const struct hvf_run_args *>(args->structureInput);
        struct hvf_run_args *out =
            static_cast<struct hvf_run_args *>(args->structureOutput);
        if (fDying[vcpu])
            return kIOReturnError;
        *out = *in;
        return hvf_vmx_vcpu_run(fVm, vcpu, in->reenter, &out->exit_reason,
                                &out->qualification, &out->kicked)
             ? kIOReturnError : kIOReturnSuccess;
    }
    default:
        return kIOReturnUnsupported;
    }
}

IOReturn HVFUserClient::doVcpuCall(uint32_t selector,
                                   IOExternalMethodArguments *args) {
    if (!args->structureInput)
        return kIOReturnBadArgument;
    uint32_t vcpu = 0;
    memcpy(&vcpu, args->structureInput, sizeof(vcpu));
    if (vcpu >= HVF_MAX_VCPU)
        return kIOReturnBadArgument;
    lck_mtx_lock(fVcpuLock[vcpu]);
    IOReturn ret = doVcpuCallLocked(selector, vcpu, args);
    lck_mtx_unlock(fVcpuLock[vcpu]);
    return ret;
}

IOReturn HVFUserClient::sVmCreate(OSObject *target, void *ref, IOExternalMethodArguments *args) {
    (void)ref; (void)args;
    return static_cast<HVFUserClient *>(target)->doVmCreate();
}

IOReturn HVFUserClient::sVmDestroy(OSObject *target, void *ref, IOExternalMethodArguments *args) {
    (void)ref; (void)args;
    return static_cast<HVFUserClient *>(target)->doVmDestroy();
}

IOReturn HVFUserClient::sVmMap(OSObject *target, void *ref, IOExternalMethodArguments *args) {
    (void)ref;
    if (!args->structureInput) return kIOReturnBadArgument;
    return static_cast<HVFUserClient *>(target)->doVmMap(
        static_cast<const struct hvf_map_args *>(args->structureInput));
}

IOReturn HVFUserClient::sVmUnmap(OSObject *target, void *ref, IOExternalMethodArguments *args) {
    (void)ref;
    if (!args->structureInput) return kIOReturnBadArgument;
    return static_cast<HVFUserClient *>(target)->doVmUnmap(
        static_cast<const struct hvf_map_args *>(args->structureInput));
}

IOReturn HVFUserClient::sVmProtect(OSObject *target, void *ref, IOExternalMethodArguments *args) {
    (void)ref;
    if (!args->structureInput) return kIOReturnBadArgument;
    return static_cast<HVFUserClient *>(target)->doVmProtect(
        static_cast<const struct hvf_map_args *>(args->structureInput));
}

IOReturn HVFUserClient::sVcpuCreate(OSObject *target, void *ref, IOExternalMethodArguments *args) {
    (void)ref;
    if (!args->structureOutput) return kIOReturnBadArgument;
    return static_cast<HVFUserClient *>(target)->doVcpuCreate(
        static_cast<struct hvf_vcpu_args *>(args->structureOutput));
}

IOReturn HVFUserClient::sVcpuDestroy(OSObject *target, void *ref, IOExternalMethodArguments *args) {
    (void)ref;
    if (!args->structureInput) return kIOReturnBadArgument;
    return static_cast<HVFUserClient *>(target)->doVcpuDestroy(
        static_cast<const struct hvf_vcpu_args *>(args->structureInput));
}

IOReturn HVFUserClient::sCapRead(OSObject *target, void *ref, IOExternalMethodArguments *args) {
    (void)target; (void)ref;
    if (!args->structureInput || !args->structureOutput)
        return kIOReturnBadArgument;
    const struct hvf_cap_args *in =
        static_cast<const struct hvf_cap_args *>(args->structureInput);
    struct hvf_cap_args *out =
        static_cast<struct hvf_cap_args *>(args->structureOutput);
    out->field = in->field;
    out->_pad = 0;
    out->value = 0;
    return hvf_vmx_cap_read(in->field, &out->value)
         ? kIOReturnBadArgument : kIOReturnSuccess;
}

IOReturn HVFUserClient::sRawCaps(OSObject *target, void *ref, IOExternalMethodArguments *args) {
    (void)target; (void)ref;
    if (!args->structureOutput)
        return kIOReturnBadArgument;
    return hvf_vmx_raw_caps(static_cast<struct hvf_rawcaps *>(args->structureOutput))
         ? kIOReturnBadArgument : kIOReturnSuccess;
}

IOReturn HVFUserClient::sVcpuKick(OSObject *target, void *ref, IOExternalMethodArguments *args) {
    (void)ref;
    if (!args->structureInput)
        return kIOReturnBadArgument;
    HVFUserClient *self = static_cast<HVFUserClient *>(target);
    const struct hvf_vcpu_args *in =
        static_cast<const struct hvf_vcpu_args *>(args->structureInput);
    /* No lock: must get through while a run holds fVcpuLock[vcpu]. */
    hvf_vmx_vcpu_kick_slot(self->fKickFlag, self->fInRun, in->vcpu);
    return kIOReturnSuccess;
}

IOReturn HVFUserClient::sVcpuCall(OSObject *target, void *ref, IOExternalMethodArguments *args) {
    uint32_t selector = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(ref));
    return static_cast<HVFUserClient *>(target)->doVcpuCall(selector, args);
}
