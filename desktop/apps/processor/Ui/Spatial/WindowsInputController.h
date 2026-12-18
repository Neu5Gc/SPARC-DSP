#pragma once
#include "Persistence/UxLabProfile.h"
#include "JuceIncludes.h"
#include "Audio/VirtualAvr/WindowsInputFormat.h"
#include <utility>

namespace xtc
{
// One in-flight transaction. Only the explicit menu action may change Windows;
// startup/Refresh are read-only, and Project loading never calls a setter.
class WindowsInputController final:private juce::Timer
{
public:
    using Format=avr::WindowsInputFormat;
    using Backend=std::function<avr::WindowsInputState(Format,const std::wstring&,const std::atomic<bool>*)>;
    explicit WindowsInputController(Backend backend=avr::windowsInputFormat):backend(std::move(backend)){}
    std::function<void(Format)> onApplied;
    ~WindowsInputController() override {stopTimer();if(job)job->cancelled=true;}
    const avr::WindowsInputState& state() const noexcept{return current;}
    bool busy() const noexcept{return bool(job);}
    void cancelCommit(){++commitGeneration;}
    void refresh(){start(Format::unknown);}
    void refreshIfDue()
    {if(!busy()&&juce::Time::getMillisecondCounterHiRes()-lastQueryMs>=5000)refresh();}
    void request(Format format){if(current.available)start(format);}
private:
    friend struct WindowsInputControllerTestAccess;
    struct Job
    {
        std::atomic<bool> ready{false},cancelled{false};
        avr::WindowsInputState result;
        unsigned generation=0;
        Format request=Format::unknown;
    };
    void start(Format request)
    {
        if(ux_lab::isReviewMode()){current={};current.error=ux_lab::disconnectedReason();return;}
        if(job)return;
        lastQueryMs=juce::Time::getMillisecondCounterHiRes();
        job=std::make_shared<Job>();job->request=request;job->generation=commitGeneration;
        const auto work=job;const auto endpoint=request==Format::unknown?std::wstring{}:current.endpoint;
        const auto operation=backend;
        if(!juce::Thread::launch([work,endpoint,operation]
        {
            try {work->result=operation(work->request,endpoint,&work->cancelled);}
            catch(const std::exception& e){work->result.error=e.what();}
            catch(...){work->result.error="Windows input query failed unexpectedly.";}
            work->ready.store(true,std::memory_order_release);
        }))
        {work->result.error="Could not start Windows input worker.";work->ready.store(true,std::memory_order_release);}
        startTimer(50);
    }
    void timerCallback() override
    {
        if(!job||!job->ready.load(std::memory_order_acquire))return;
        const auto work=std::exchange(job,{});stopTimer();current=work->result;
        if(current.applied&&work->generation==commitGeneration&&onApplied)onApplied(work->request);
    }
    Backend backend;
    avr::WindowsInputState current;
    std::shared_ptr<Job> job;
    unsigned commitGeneration=0;
    double lastQueryMs=0;
};
}
