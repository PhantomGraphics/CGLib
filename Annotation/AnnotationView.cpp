#include "Core/TextRenderer.h"
#include "CGLib/VkAppBase/VkAppBase.h"
#include "CGLib/VulkanGraphics/VulkanImage.h"
#include "CGLib/VulkanGraphics/VulkanSampler.h"
#include "CGLib/VulkanGraphics/SpvLoader.h"
#include <glm/gtc/matrix_transform.hpp>
#include "CGLib/VkAppBase/ScenarioRunner/ScenarioRunner.h"
#include <sstream>
#include <fstream>
#include <iterator>
using namespace Phantom;
class AnnotationApp : public VKG::VkAppBase, public IScenarioDispatcher {
public:
    AnnotationApp():VkAppBase(960,640,"Annotations") {}
    std::string fontPath=ANNOTATION_FIXTURE;
    unsigned limit=0;
    bool failed=false;
    ScenarioRunner scenario;
    std::vector<std::string> responses;
    void dispatch(const std::string& command) override {
        std::istringstream input(command); std::string op; input>>op;
        if(op=="status") responses.push_back(failed?"failed":"ready");
        else if(op=="resize") {int w=0,h=0; input>>w>>h; if(w>=320 && h>=240) {glfwSetWindowSize(getWindow().get(),w,h); responses.push_back("ok");} else responses.push_back("error");}
        else if(op=="screenshot") {std::string path; input>>path; requestScreenshot(path); responses.push_back("ok");}
        else if(op=="wait") responses.push_back("ok");
        else responses.push_back("error");
    }
    std::vector<std::string> collectResponses() override {auto out=std::move(responses); responses.clear(); return out;}
protected:
    void onInit() override {
        std::ifstream f(fontPath,std::ios::binary); std::vector<unsigned char> bytes{std::istreambuf_iterator<char>(f),{}};
        failed=!font_.load(bytes);
        unsigned char pixels[]={255,100,30,255,30,170,255,255,30,170,255,255,255,100,30,255};
        failed=failed || !VKG::VulkanImage::createFromPixelsRGBA8(getContext(),getCommandPool(),pixels,2,2,false,image_,memory_,view_);
        failed=failed || !sampler_.create(getDevice(),VK_FILTER_NEAREST);
        setExitCondition([this]{return failed || scenario.isFinished() || (limit && frames_>=limit);});
    }
    void onSwapChainCreated() override {
        if(failed) return;
        auto vert=VKG::loadSPV(ANNOTATION_SHADER_DIR "/annotation.vert.spv"),frag=VKG::loadSPV(ANNOTATION_SHADER_DIR "/annotation.frag.spv");
        failed=!billboards_.create(getContext(),getRenderPass(),MAX_FRAMES_IN_FLIGHT,128,vert,frag)
            || !text_.create(getContext(),getRenderPass(),MAX_FRAMES_IN_FLIGHT,4096,font_,28,vert,frag);
    }
    void onSwapChainDestroying() override {billboards_.destroy(getDevice()); text_.destroy(getDevice());}
    void onUpdate(uint32_t frame) override {
        if(scenario.isActive()) scenario.tick(*this,collectResponses());
        if(failed) return;
        auto extent=getExtent(); camera_.viewport={extent.width,extent.height};
        camera_.view=glm::lookAt(Math::Vector3df(0,1,5),Math::Vector3df(0),Math::Vector3df(0,1,0));
        camera_.projection=glm::perspective(glm::radians(50.f),float(extent.width)/extent.height,0.1f,100.f); camera_.projection[1][1]*=-1;
        std::vector<Annotation::Billboard> markers;
        for(int i=0;i<3;++i) {
            Annotation::Billboard b; b.position={float(i-1)*1.4f,0,0}; b.texture={view_,sampler_.get()}; b.size={0.8f,0.8f};
            if(i==1) {b.sizeMode=Annotation::SizeMode::Pixels; b.size={90,90};}
            if(i==2) b.facing=Annotation::Facing::Axis;
            markers.push_back(b);
        }
        failed=!billboards_.prepareFrame(frame,camera_,markers);
        Annotation::TextRequest labels[2];
        labels[0].text="A B  \xe6\x97\xa5\xe6\x9c\xac\xe8\xaa\x9e\nHUD"; labels[0].position={30,65,0}; labels[0].screen=true;
        labels[1].text="3D label"; labels[1].position={0,0.7f,0}; labels[1].alignment=Text::Alignment::Center;
        failed=failed || !text_.prepareFrame(frame,getCommandPool(),camera_,labels);
        ++frames_;
    }
    void onRender(VkCommandBuffer cmd,uint32_t frame,uint32_t) override {if(!failed) {billboards_.render(cmd,frame); text_.render(cmd,frame);}}
    void onCleanup() override {
        billboards_.destroy(getDevice()); text_.destroy(getDevice()); sampler_.destroy(getDevice());
        if(view_) vkDestroyImageView(getDevice(),view_,nullptr); if(image_) vkDestroyImage(getDevice(),image_,nullptr); if(memory_) vkFreeMemory(getDevice(),memory_,nullptr);
    }
private:
    Text::FontFace font_; Annotation::BillboardRenderer billboards_; Annotation::TextRenderer text_; Annotation::Camera camera_;
    VKG::VulkanSampler sampler_; VkImage image_{}; VkDeviceMemory memory_{}; VkImageView view_{}; unsigned frames_{};
};
int main(int argc,char** argv) {
    AnnotationApp app;
    for(int i=1;i+1<argc;++i) {if(std::string_view(argv[i])=="--run-scenario") {if(!app.scenario.load(argv[++i])) return 1;} else if(std::string_view(argv[i])=="--font") app.fontPath=argv[++i]; else if(std::string_view(argv[i])=="--frames") app.limit=static_cast<unsigned>(std::atoi(argv[++i]));}
    return app.run(argc,argv) && !app.failed && !app.scenario.hasFailed()?0:1;
}
